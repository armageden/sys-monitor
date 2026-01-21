#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <ctype.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>
#include <math.h>

// --- Logic from sys-M_t.c (Adapted) ---

typedef struct {
    int pid;
    char name[256];
    char user[256];
    unsigned long utime;
    unsigned long stime;
    double cpu_percent;
    int nice_value;
} ProcessInfo;

typedef struct {
    int pid;
    unsigned long utime;
    unsigned long stime;
} ProcessCpuState;

typedef struct {
    unsigned long long user;
    unsigned long long nice;
    unsigned long long system;
    unsigned long long idle;
    unsigned long long iowait;
    unsigned long long irq;
    unsigned long long softirq;
    unsigned long long steal;
} SystemCpuStats;

ProcessInfo *processes = NULL;
int process_count = 0;
int process_capacity = 0;

ProcessCpuState *prev_proc_states = NULL;
int prev_proc_count = 0;
int prev_proc_capacity = 0;

SystemCpuStats prev_sys;
int first_run = 1;

// Global Stats
double global_cpu_usage = 0.0;
double global_mem_usage = 0.0;
unsigned long global_mem_total = 0;
unsigned long global_mem_used = 0;
double global_disk_usage = 0.0;
unsigned long global_disk_total = 0;
unsigned long global_disk_used = 0;

// History for Graphs
#define HISTORY_SIZE 60
double cpu_history[HISTORY_SIZE];
double mem_history[HISTORY_SIZE];
int history_idx = 0;

// GTK Widgets
GtkWidget *window;
GtkWidget *tree_view;
GtkListStore *list_store;
GtkTreeModelFilter *filter_model;
GtkWidget *status_bar;
guint status_context_id;
GtkWidget *search_entry;

// Dashboard Widgets
GtkWidget *lbl_cpu_val;
GtkWidget *draw_cpu;
GtkWidget *lbl_mem_val;
GtkWidget *draw_mem;
GtkWidget *lbl_disk_val;
GtkWidget *level_disk;
GtkWidget *lbl_tasks_val;

// Helper: Get System CPU Stats
void get_system_cpu_stats(SystemCpuStats *stats) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return;
    char buf[256];
    if (fgets(buf, sizeof(buf), f)) {
        sscanf(buf, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
               &stats->user, &stats->nice, &stats->system, &stats->idle,
               &stats->iowait, &stats->irq, &stats->softirq, &stats->steal);
    }
    fclose(f);
}

// Helper: Get Memory Stats
void get_mem_stats() {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return;
    
    char buf[256];
    unsigned long total = 0, available = 0;
    
    while (fgets(buf, sizeof(buf), f)) {
        if (strncmp(buf, "MemTotal:", 9) == 0) {
            sscanf(buf, "MemTotal: %lu kB", &total);
        } else if (strncmp(buf, "MemAvailable:", 13) == 0) {
            sscanf(buf, "MemAvailable: %lu kB", &available);
        }
    }
    fclose(f);
    
    if (total > 0) {
        global_mem_total = total;
        global_mem_used = total - available;
        global_mem_usage = (double)global_mem_used / total;
    }
}

// Helper: Get Disk Stats
void get_disk_stats() {
    struct statvfs stat;
    if (statvfs("/", &stat) == 0) {
        unsigned long total = stat.f_blocks * stat.f_frsize;
        unsigned long available = stat.f_bavail * stat.f_frsize;
        unsigned long used = total - available;
        
        global_disk_total = total;
        global_disk_used = used;
        global_disk_usage = (double)used / total;
    }
}

// Helper: Get User Name
void get_user_name(int uid, char *buf, size_t len) {
    snprintf(buf, len, "%d", uid); // Simplified
}

// Comparison for bsearch
int compare_proc_state(const void *a, const void *b) {
    return ((ProcessCpuState*)a)->pid - ((ProcessCpuState*)b)->pid;
}

// Update Process List Logic
void update_data() {
    SystemCpuStats curr_sys;
    get_system_cpu_stats(&curr_sys);
    get_mem_stats();
    get_disk_stats();
    
    if (first_run) {
        prev_sys = curr_sys;
        first_run = 0;
        // Alloc initial
        prev_proc_capacity = 1024;
        prev_proc_states = malloc(sizeof(ProcessCpuState) * prev_proc_capacity);
        
        // Init history
        for(int i=0; i<HISTORY_SIZE; i++) {
            cpu_history[i] = 0.0;
            mem_history[i] = 0.0;
        }
        return; // Skip first calc
    }

    unsigned long long prev_total = prev_sys.user + prev_sys.nice + prev_sys.system + prev_sys.idle +
                                    prev_sys.iowait + prev_sys.irq + prev_sys.softirq + prev_sys.steal;
    unsigned long long curr_total = curr_sys.user + curr_sys.nice + curr_sys.system + curr_sys.idle +
                                    curr_sys.iowait + curr_sys.irq + curr_sys.softirq + curr_sys.steal;
    
    unsigned long long total_diff = curr_total - prev_total;
    if (total_diff == 0) total_diff = 1;
    
    // Calculate Global CPU
    unsigned long long idle_diff = curr_sys.idle - prev_sys.idle;
    global_cpu_usage = 1.0 - ((double)idle_diff / total_diff);
    
    // Update History
    cpu_history[history_idx] = global_cpu_usage;
    mem_history[history_idx] = global_mem_usage;
    history_idx = (history_idx + 1) % HISTORY_SIZE;

    int curr_state_capacity = prev_proc_capacity;
    int curr_state_count = 0;
    ProcessCpuState *curr_proc_states = malloc(sizeof(ProcessCpuState) * curr_state_capacity);

    DIR *proc_dir = opendir("/proc");
    if (proc_dir) {
        struct dirent *entry;
        process_count = 0;
        
        while ((entry = readdir(proc_dir)) != NULL) {
            if (!isdigit(*entry->d_name)) continue;
            
            int pid = atoi(entry->d_name);
            char path[512];
            snprintf(path, sizeof(path), "/proc/%s/stat", entry->d_name);
            
            FILE *f = fopen(path, "r");
            if (!f) continue;
            
            char buf[1024];
            if (fgets(buf, sizeof(buf), f)) {
                char *lparen = strchr(buf, '(');
                char *rparen = strrchr(buf, ')');
                if (lparen && rparen && rparen > lparen) {
                    *lparen = '\0';
                    *rparen = '\0';
                    
                    ProcessInfo p;
                    p.pid = pid;
                    strncpy(p.name, lparen + 1, 255);
                    
                    char *rest = rparen + 2;
                    unsigned long utime, stime;
                    long nice;
                    unsigned long dummy_ul;
                    int dummy_i;
                    char dummy_c;
                    
                    sscanf(rest, "%c %d %d %d %d %d %lu %lu %lu %lu %lu %lu %lu %ld %ld %ld %ld %ld",
                           &dummy_c, &dummy_i, &dummy_i, &dummy_i, &dummy_i, &dummy_i, &dummy_ul, 
                           &dummy_ul, &dummy_ul, &dummy_ul, &dummy_ul, 
                           &utime, &stime, 
                           &dummy_ul, &dummy_ul, &dummy_ul, &dummy_ul, &nice);
                    
                    p.utime = utime;
                    p.stime = stime;
                    p.nice_value = (int)nice;
                    
                    // Save state
                    if (curr_state_count >= curr_state_capacity) {
                        curr_state_capacity *= 2;
                        curr_proc_states = realloc(curr_proc_states, sizeof(ProcessCpuState) * curr_state_capacity);
                    }
                    curr_proc_states[curr_state_count].pid = pid;
                    curr_proc_states[curr_state_count].utime = utime;
                    curr_proc_states[curr_state_count].stime = stime;
                    curr_state_count++;

                    // Calc CPU
                    p.cpu_percent = 0.0;
                    if (prev_proc_states) {
                        ProcessCpuState key = { .pid = pid };
                        ProcessCpuState *found = bsearch(&key, prev_proc_states, prev_proc_count, sizeof(ProcessCpuState), compare_proc_state);
                        if (found) {
                            unsigned long proc_diff = (utime + stime) - (found->utime + found->stime);
                            p.cpu_percent = (double)proc_diff / total_diff * 100.0 * sysconf(_SC_NPROCESSORS_ONLN);
                        }
                    }
                    
                    // User
                    struct stat s;
                    if (stat(path, &s) == 0) {
                        get_user_name(s.st_uid, p.user, sizeof(p.user));
                    } else {
                        strcpy(p.user, "root");
                    }

                    if (process_capacity == 0) {
                        process_capacity = 1024;
                        processes = malloc(sizeof(ProcessInfo) * process_capacity);
                    }
                    if (process_count >= process_capacity) {
                         process_capacity *= 2;
                         processes = realloc(processes, sizeof(ProcessInfo) * process_capacity);
                    }
                    
                    processes[process_count++] = p;
                }
            }
            fclose(f);
        }
        closedir(proc_dir);
    }
    
    if (prev_proc_states) free(prev_proc_states);
    prev_proc_states = curr_proc_states;
    prev_proc_count = curr_state_count;
    prev_proc_capacity = curr_state_capacity;
    
    qsort(prev_proc_states, prev_proc_count, sizeof(ProcessCpuState), compare_proc_state);
    prev_sys = curr_sys;
}

// --- GTK Functions ---

enum {
    COL_PID,
    COL_NAME,
    COL_USER,
    COL_CPU,
    COL_NICE,
    COL_COLOR,
    NUM_COLS
};

// Drawing Function for Graphs
gboolean on_draw_graph(GtkWidget *widget, cairo_t *cr, gpointer data) {
    double *history = (double*)data;
    guint width = gtk_widget_get_allocated_width(widget);
    guint height = gtk_widget_get_allocated_height(widget);
    
    // Background
    // cairo_set_source_rgb(cr, 0.14, 0.16, 0.23); // #24283b
    // cairo_paint(cr);
    
    // Grid
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.1);
    cairo_set_line_width(cr, 1.0);
    for(int i=0; i<4; i++) {
        double y = height * i / 4.0;
        cairo_move_to(cr, 0, y);
        cairo_line_to(cr, width, y);
    }
    cairo_stroke(cr);
    
    // Line
    if (history == cpu_history) cairo_set_source_rgb(cr, 0.97, 0.46, 0.56); // Red/Pink
    else cairo_set_source_rgb(cr, 0.88, 0.69, 0.41); // Orange/Yellow
    
    cairo_set_line_width(cr, 2.0);
    
    double step = (double)width / (HISTORY_SIZE - 1);
    
    for (int i = 0; i < HISTORY_SIZE; i++) {
        // We need to read from history_idx (oldest) to current
        int idx = (history_idx + i) % HISTORY_SIZE;
        double val = history[idx];
        double x = i * step;
        double y = height - (val * height);
        
        if (i == 0) cairo_move_to(cr, x, y);
        else cairo_line_to(cr, x, y);
    }
    cairo_stroke_preserve(cr);
    
    // Fill
    if (history == cpu_history) cairo_set_source_rgba(cr, 0.97, 0.46, 0.56, 0.2);
    else cairo_set_source_rgba(cr, 0.88, 0.69, 0.41, 0.2);
    
    cairo_line_to(cr, width, height);
    cairo_line_to(cr, 0, height);
    cairo_close_path(cr);
    cairo_fill(cr);
    
    return FALSE;
}

gboolean refresh_ui(gpointer data) {
    (void)data;
    update_data();
    
    // Update Dashboard Labels
    char buf[64];
    snprintf(buf, sizeof(buf), "%.1f%%", global_cpu_usage * 100.0);
    gtk_label_set_text(GTK_LABEL(lbl_cpu_val), buf);
    gtk_widget_queue_draw(draw_cpu); // Redraw graph
    
    snprintf(buf, sizeof(buf), "%.1f GB", (double)global_mem_used / 1024.0 / 1024.0);
    gtk_label_set_text(GTK_LABEL(lbl_mem_val), buf);
    gtk_widget_queue_draw(draw_mem); // Redraw graph
    
    snprintf(buf, sizeof(buf), "%.1f GB", (double)global_disk_used / 1024.0 / 1024.0 / 1024.0);
    gtk_label_set_text(GTK_LABEL(lbl_disk_val), buf);
    gtk_level_bar_set_value(GTK_LEVEL_BAR(level_disk), global_disk_usage);
    
    snprintf(buf, sizeof(buf), "%d", process_count);
    gtk_label_set_text(GTK_LABEL(lbl_tasks_val), buf);
    
    // Update List
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree_view));
    GtkTreeModel *model;
    GtkTreeIter iter;
    gint selected_pid = -1;
    
    // We need to check selection on the FILTER model, then convert to child model to get PID?
    // Actually, selection is on the view, which uses filter model.
    if (gtk_tree_selection_get_selected(selection, &model, &iter)) {
        gtk_tree_model_get(model, &iter, COL_PID, &selected_pid, -1);
    }
    
    gtk_list_store_clear(list_store);
    
    // Sort processes array by CPU
    int compare_proc_cpu(const void *a, const void *b) {
        ProcessInfo *pa = (ProcessInfo *)a;
        ProcessInfo *pb = (ProcessInfo *)b;
        if (pb->cpu_percent > pa->cpu_percent) return 1;
        if (pb->cpu_percent < pa->cpu_percent) return -1;
        return 0;
    }
    qsort(processes, process_count, sizeof(ProcessInfo), compare_proc_cpu);
    
    // GtkTreeIter new_selected_iter;
    // gboolean selection_found = FALSE;

    for (int i = 0; i < process_count; i++) {
        GtkTreeIter iter;
        gtk_list_store_append(list_store, &iter);
        
        // Color logic
        const char *color = NULL;
        if (processes[i].cpu_percent > 50.0) color = "#ff5555"; // Red
        else if (processes[i].cpu_percent > 20.0) color = "#f1fa8c"; // Yellow
        
        gtk_list_store_set(list_store, &iter,
                           COL_PID, processes[i].pid,
                           COL_NAME, processes[i].name,
                           COL_USER, processes[i].user,
                           COL_CPU, processes[i].cpu_percent,
                           COL_NICE, processes[i].nice_value,
                           COL_COLOR, color,
                           -1);
                           
        if (processes[i].pid == selected_pid) {
            // new_selected_iter = iter;
            // selection_found = TRUE;
        }
    }
    
    // if (selection_found) {
    //    gtk_tree_selection_select_iter(selection, &new_selected_iter);
    // }
    return TRUE;
}

// Search Filter Function
gboolean visible_func(GtkTreeModel *model, GtkTreeIter *iter, gpointer data) {
    (void)data;
    const char *search_text = gtk_entry_get_text(GTK_ENTRY(search_entry));
    if (!search_text || strlen(search_text) == 0) return TRUE;
    
    char *name;
    gtk_tree_model_get(model, iter, COL_NAME, &name, -1);
    if (!name) return FALSE;
    
    // Case insensitive search
    char *lower_name = g_utf8_strdown(name, -1);
    char *lower_search = g_utf8_strdown(search_text, -1);
    
    gboolean visible = (strstr(lower_name, lower_search) != NULL);
    
    g_free(lower_name);
    g_free(lower_search);
    g_free(name);
    
    return visible;
}

void on_search_changed(GtkSearchEntry *entry, gpointer data) {
    (void)entry;
    (void)data;
    gtk_tree_model_filter_refilter(filter_model);
}

void on_kill_clicked(GtkButton *button, gpointer data) {
    (void)button;
    (void)data;
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree_view));
    GtkTreeModel *model;
    GtkTreeIter iter;
    
    if (gtk_tree_selection_get_selected(selection, &model, &iter)) {
        gint pid;
        gtk_tree_model_get(model, &iter, COL_PID, &pid, -1);
        
        if (kill(pid, SIGKILL) == 0) {
            gtk_statusbar_push(GTK_STATUSBAR(status_bar), status_context_id, "Killed process");
        } else {
            gtk_statusbar_push(GTK_STATUSBAR(status_bar), status_context_id, "Failed to kill process");
        }
    }
}

void on_renice_clicked(GtkButton *button, gpointer data) {
    (void)button;
    (void)data;
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree_view));
    GtkTreeModel *model;
    GtkTreeIter iter;
    
    if (gtk_tree_selection_get_selected(selection, &model, &iter)) {
        gint pid;
        gtk_tree_model_get(model, &iter, COL_PID, &pid, -1);
        
        if (setpriority(PRIO_PROCESS, pid, 10) == 0) {
            gtk_statusbar_push(GTK_STATUSBAR(status_bar), status_context_id, "Reniced process to 10");
        } else {
            gtk_statusbar_push(GTK_STATUSBAR(status_bar), status_context_id, "Failed to renice process");
        }
    }
}

void on_gaming_clicked(GtkButton *button, gpointer data) {
    (void)button;
    (void)data;
    system("systemctl stop docker 2>/dev/null");
    system("systemctl stop snapd 2>/dev/null");
    system("pkill baloo_file");
    system("sync; echo 1 > /proc/sys/vm/drop_caches");
    gtk_statusbar_push(GTK_STATUSBAR(status_bar), status_context_id, "Gaming Mode Activated");
}

void on_drop_cache_clicked(GtkButton *button, gpointer data) {
    (void)button;
    (void)data;
    system("sync; echo 1 > /proc/sys/vm/drop_caches");
    gtk_statusbar_push(GTK_STATUSBAR(status_bar), status_context_id, "Caches Dropped");
}

void apply_css() {
    GtkCssProvider *provider = gtk_css_provider_new();
    const char *css = 
        "window { background-color: #1a1b26; color: #a9b1d6; font-family: 'Sans'; font-size: 11pt; }"
        "headerbar { background-color: #16161e; color: #c0caf5; border-bottom: 1px solid #414868; min-height: 46px; }"
        "button { background-color: #24283b; color: #c0caf5; border: 1px solid #414868; border-radius: 6px; padding: 4px 8px; }"
        "button:hover { background-color: #414868; border-color: #7aa2f7; }"
        "button:active { background-color: #7aa2f7; color: #1a1b26; }"
        ".card { background-color: #24283b; border-radius: 12px; border: 1px solid #414868; padding: 16px; margin: 8px; }"
        ".card-title { font-weight: bold; font-size: 10pt; color: #7aa2f7; }"
        ".card-value { font-weight: bold; font-size: 18pt; color: #c0caf5; }"
        "levelbar block { min-height: 6px; border-radius: 3px; }"
        "levelbar.disk block.high { background-color: #bb9af7; }"
        "levelbar.disk block.low { background-color: #7aa2f7; }"
        "treeview { background-color: #1a1b26; color: #c0caf5; border: none; }"
        "treeview:selected { background-color: #3d59a1; color: #ffffff; }"
        "treeview header button { background-color: #16161e; color: #7aa2f7; font-weight: bold; border: none; }"
        "statusbar { background-color: #16161e; color: #565f89; padding: 4px; }"
        "entry { background-color: #24283b; color: #c0caf5; border: 1px solid #414868; border-radius: 6px; }";
        
    gtk_css_provider_load_from_data(provider, css, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
                                              GTK_STYLE_PROVIDER(provider),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

GtkWidget* create_stat_card(const char *title, const char *icon_name, GtkWidget **out_val_lbl, GtkWidget **out_viz, gboolean is_graph) {
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(card), "card");
    
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(card), header, FALSE, FALSE, 0);
    
    GtkWidget *icon = gtk_image_new_from_icon_name(icon_name, GTK_ICON_SIZE_MENU);
    gtk_box_pack_start(GTK_BOX(header), icon, FALSE, FALSE, 0);
    
    GtkWidget *lbl_title = gtk_label_new(title);
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl_title), "card-title");
    gtk_box_pack_start(GTK_BOX(header), lbl_title, FALSE, FALSE, 0);
    
    GtkWidget *lbl_val = gtk_label_new("---");
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl_val), "card-value");
    gtk_box_pack_start(GTK_BOX(card), lbl_val, FALSE, FALSE, 0);
    
    if (out_viz) {
        if (is_graph) {
            GtkWidget *area = gtk_drawing_area_new();
            gtk_widget_set_size_request(area, -1, 40); // Height for graph
            gtk_box_pack_start(GTK_BOX(card), area, TRUE, TRUE, 0);
            *out_viz = area;
        } else {
            GtkWidget *level = gtk_level_bar_new();
            gtk_level_bar_set_mode(GTK_LEVEL_BAR(level), GTK_LEVEL_BAR_MODE_CONTINUOUS);
            gtk_box_pack_start(GTK_BOX(card), level, FALSE, FALSE, 0);
            *out_viz = level;
        }
    }
    
    *out_val_lbl = lbl_val;
    return card;
}

int main(int argc, char *argv[]) {
    gtk_init(&argc, &argv);
    apply_css();
    
    window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(window), 1000, 700);
    g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    
    // Header Bar
    GtkWidget *header = gtk_header_bar_new();
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
    gtk_header_bar_set_title(GTK_HEADER_BAR(header), "sys-M_t");
    gtk_header_bar_set_subtitle(GTK_HEADER_BAR(header), "System Monitor");
    gtk_window_set_titlebar(GTK_WINDOW(window), header);
    
    // Search Entry
    search_entry = gtk_search_entry_new();
    gtk_widget_set_size_request(search_entry, 300, -1);
    g_signal_connect(search_entry, "search-changed", G_CALLBACK(on_search_changed), NULL);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), search_entry);
    
    // Actions
    GtkWidget *box_tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), box_tools);
    
    GtkWidget *btn_gaming = gtk_button_new_from_icon_name("input-gaming-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(btn_gaming, "Gaming Mode");
    g_signal_connect(btn_gaming, "clicked", G_CALLBACK(on_gaming_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(box_tools), btn_gaming, FALSE, FALSE, 0);
    
    GtkWidget *btn_cache = gtk_button_new_from_icon_name("user-trash-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(btn_cache, "Drop Caches");
    g_signal_connect(btn_cache, "clicked", G_CALLBACK(on_drop_cache_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(box_tools), btn_cache, FALSE, FALSE, 0);

    // --- Dashboard View ---
    GtkWidget *dashboard_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(dashboard_vbox), 10);
    gtk_container_add(GTK_CONTAINER(window), dashboard_vbox);
    
    // Stat Cards
    GtkWidget *cards_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_box_pack_start(GTK_BOX(dashboard_vbox), cards_box, FALSE, FALSE, 0);
    
    GtkWidget *card_cpu = create_stat_card("Total CPU", "cpu", &lbl_cpu_val, &draw_cpu, TRUE);
    g_signal_connect(draw_cpu, "draw", G_CALLBACK(on_draw_graph), cpu_history);
    gtk_box_pack_start(GTK_BOX(cards_box), card_cpu, TRUE, TRUE, 0);
    
    GtkWidget *card_mem = create_stat_card("Memory", "drive-harddisk", &lbl_mem_val, &draw_mem, TRUE);
    g_signal_connect(draw_mem, "draw", G_CALLBACK(on_draw_graph), mem_history);
    gtk_box_pack_start(GTK_BOX(cards_box), card_mem, TRUE, TRUE, 0);
    
    GtkWidget *card_disk = create_stat_card("Disk (Root)", "drive-multidisk", &lbl_disk_val, &level_disk, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(level_disk), "disk");
    gtk_box_pack_start(GTK_BOX(cards_box), card_disk, TRUE, TRUE, 0);
    
    GtkWidget *card_tasks = create_stat_card("Active Tasks", "system-run", &lbl_tasks_val, NULL, FALSE);
    gtk_box_pack_start(GTK_BOX(cards_box), card_tasks, TRUE, TRUE, 0);
    
    // Process List in Dashboard
    GtkWidget *list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_box_pack_start(GTK_BOX(dashboard_vbox), list_box, TRUE, TRUE, 0);
    
    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_box_pack_start(GTK_BOX(list_box), toolbar, FALSE, FALSE, 0);
    
    GtkWidget *btn_kill = gtk_button_new_with_label("Kill Selected");
    g_signal_connect(btn_kill, "clicked", G_CALLBACK(on_kill_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(toolbar), btn_kill, FALSE, FALSE, 0);
    
    GtkWidget *btn_renice = gtk_button_new_with_label("Renice Selected");
    g_signal_connect(btn_renice, "clicked", G_CALLBACK(on_renice_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(toolbar), btn_renice, FALSE, FALSE, 0);
    
    list_store = gtk_list_store_new(NUM_COLS, G_TYPE_INT, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_DOUBLE, G_TYPE_INT, G_TYPE_STRING);
    
    // Filter Model
    filter_model = GTK_TREE_MODEL_FILTER(gtk_tree_model_filter_new(GTK_TREE_MODEL(list_store), NULL));
    gtk_tree_model_filter_set_visible_func(filter_model, visible_func, NULL, NULL);
    
    tree_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(filter_model));
    
    GtkCellRenderer *renderer;
    
    renderer = gtk_cell_renderer_text_new();
    GtkTreeViewColumn *col_pid = gtk_tree_view_column_new_with_attributes("PID", renderer, "text", COL_PID, "foreground", COL_COLOR, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree_view), col_pid);
    
    renderer = gtk_cell_renderer_text_new();
    GtkTreeViewColumn *col_name = gtk_tree_view_column_new_with_attributes("Name", renderer, "text", COL_NAME, "foreground", COL_COLOR, NULL);
    gtk_tree_view_column_set_sort_column_id(col_name, COL_NAME);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree_view), col_name);
    
    renderer = gtk_cell_renderer_text_new();
    GtkTreeViewColumn *col_user = gtk_tree_view_column_new_with_attributes("User", renderer, "text", COL_USER, "foreground", COL_COLOR, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree_view), col_user);
    
    renderer = gtk_cell_renderer_text_new();
    GtkTreeViewColumn *col_cpu = gtk_tree_view_column_new_with_attributes("CPU %", renderer, "text", COL_CPU, "foreground", COL_COLOR, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree_view), col_cpu);
    
    renderer = gtk_cell_renderer_text_new();
    GtkTreeViewColumn *col_nice = gtk_tree_view_column_new_with_attributes("Nice", renderer, "text", COL_NICE, "foreground", COL_COLOR, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree_view), col_nice);
    
    GtkWidget *scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scrolled), tree_view);
    gtk_box_pack_start(GTK_BOX(list_box), scrolled, TRUE, TRUE, 0);
    
    // Status Bar
    status_bar = gtk_statusbar_new();
    status_context_id = gtk_statusbar_get_context_id(GTK_STATUSBAR(status_bar), "Default");
    gtk_box_pack_start(GTK_BOX(dashboard_vbox), status_bar, FALSE, FALSE, 0);
    
    // Timer
    g_timeout_add(1000, refresh_ui, NULL); // Faster update for graphs (1s)
    
    gtk_widget_show_all(window);
    gtk_main();
    
    return 0;
}
