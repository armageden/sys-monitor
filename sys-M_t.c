#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ncurses.h>
#include <dirent.h>
#include <ctype.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <signal.h>
#include <pthread.h>
#include <time.h>
#include <errno.h>

// Configuration
#define CHECK_INTERVAL_MS 2000
#define CPU_THRESHOLD 50.0
#define HISTORY_LENGTH 10

// Colors
#define COLOR_NORMAL 1
#define COLOR_WARN 2
#define COLOR_CRIT 3
#define COLOR_INFO 4
#define COLOR_HEADER 5

typedef struct {
    int pid;
    char name[256];
    char user[256];
    unsigned long utime;
    unsigned long stime;
    unsigned long long start_time;
    double cpu_percent;
    double cpu_history[HISTORY_LENGTH];
    int history_idx;
    int nice_value;
} ProcessInfo;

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

// Global State
ProcessInfo *processes = NULL;
int process_count = 0;
int process_capacity = 0;
pthread_mutex_t data_lock = PTHREAD_MUTEX_INITIALIZER;
int running = 1;
char status_msg[256] = "Status: Active";
char action_log[5][256];
int log_idx = 0;

// Function Prototypes
void init_ncurses();
void cleanup_ncurses();
void update_process_list();
void draw_ui();
void handle_input();
void log_action(const char *msg);
void perform_gaming_mode();
void drop_caches();
void kill_process(int pid);
void renice_process(int pid, int val);

// Helper to read system uptime
double get_uptime() {
    FILE *f = fopen("/proc/uptime", "r");
    if (!f) return 0;
    double uptime;
    fscanf(f, "%lf", &uptime);
    fclose(f);
    return uptime;
}

// Helper to read system CPU stats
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

// Helper to get user name from UID
void get_user_name(int uid, char *buf, size_t len) {
    // Simplified: just print UID for now to avoid getpwuid overhead in loop
    // In a full app, cache this mapping
    snprintf(buf, len, "%d", uid);
}

void log_action(const char *msg) {
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    char time_str[9];
    strftime(time_str, sizeof(time_str), "%H:%M:%S", t);
    
    snprintf(action_log[log_idx], 256, "[%s] %s", time_str, msg);
    log_idx = (log_idx + 1) % 5;
}

// Helper struct for previous process state
typedef struct {
    int pid;
    unsigned long utime;
    unsigned long stime;
} ProcessCpuState;

ProcessCpuState *prev_proc_states = NULL;
int prev_proc_count = 0;
int prev_proc_capacity = 0;

// Comparison for qsort/bsearch of ProcessCpuState
int compare_proc_state(const void *a, const void *b) {
    return ((ProcessCpuState*)a)->pid - ((ProcessCpuState*)b)->pid;
}

void *monitor_thread(void *arg) {
    (void)arg;
    SystemCpuStats prev_sys, curr_sys;
    get_system_cpu_stats(&prev_sys);
    
    // Initial allocation for previous states
    prev_proc_capacity = 1024;
    prev_proc_states = malloc(sizeof(ProcessCpuState) * prev_proc_capacity);

    while (running) {
        pthread_mutex_lock(&data_lock);
        
        get_system_cpu_stats(&curr_sys);
        
        unsigned long long prev_total = prev_sys.user + prev_sys.nice + prev_sys.system + prev_sys.idle +
                                        prev_sys.iowait + prev_sys.irq + prev_sys.softirq + prev_sys.steal;
        unsigned long long curr_total = curr_sys.user + curr_sys.nice + curr_sys.system + curr_sys.idle +
                                        curr_sys.iowait + curr_sys.irq + curr_sys.softirq + curr_sys.steal;
        
        unsigned long long total_diff = curr_total - prev_total;
        if (total_diff == 0) total_diff = 1; // Avoid div by zero

        // Temporary storage for current states to become previous states next time
        int curr_state_capacity = prev_proc_capacity;
        int curr_state_count = 0;
        ProcessCpuState *curr_proc_states = malloc(sizeof(ProcessCpuState) * curr_state_capacity);

        DIR *proc_dir = opendir("/proc");
        if (proc_dir) {
            struct dirent *entry;
            
            process_count = 0; // Reset for this pass
            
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
                        
                        // Save state for next time
                        if (curr_state_count >= curr_state_capacity) {
                            curr_state_capacity *= 2;
                            curr_proc_states = realloc(curr_proc_states, sizeof(ProcessCpuState) * curr_state_capacity);
                        }
                        curr_proc_states[curr_state_count].pid = pid;
                        curr_proc_states[curr_state_count].utime = utime;
                        curr_proc_states[curr_state_count].stime = stime;
                        curr_state_count++;

                        // Calculate CPU % using previous state
                        p.cpu_percent = 0.0;
                        if (prev_proc_states) {
                            ProcessCpuState key = { .pid = pid };
                            ProcessCpuState *found = bsearch(&key, prev_proc_states, prev_proc_count, sizeof(ProcessCpuState), compare_proc_state);
                            if (found) {
                                unsigned long proc_diff = (utime + stime) - (found->utime + found->stime);
                                p.cpu_percent = (double)proc_diff / total_diff * 100.0 * sysconf(_SC_NPROCESSORS_ONLN);
                            }
                        }
                        
                        // Get User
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
        
        // Update previous states
        if (prev_proc_states) free(prev_proc_states);
        prev_proc_states = curr_proc_states;
        prev_proc_count = curr_state_count;
        prev_proc_capacity = curr_state_capacity;
        
        // Sort for binary search next time
        qsort(prev_proc_states, prev_proc_count, sizeof(ProcessCpuState), compare_proc_state);

        prev_sys = curr_sys;
        pthread_mutex_unlock(&data_lock);
        
        sleep(2);
    }
    if (prev_proc_states) free(prev_proc_states);
    return NULL;
}

int compare_cpu(const void *a, const void *b) {
    ProcessInfo *pa = (ProcessInfo *)a;
    ProcessInfo *pb = (ProcessInfo *)b;
    if (pb->cpu_percent > pa->cpu_percent) return 1;
    if (pb->cpu_percent < pa->cpu_percent) return -1;
    return 0;
}

void init_ncurses() {
    initscr();
    cbreak();
    noecho();
    curs_set(0);
    nodelay(stdscr, TRUE);
    keypad(stdscr, TRUE);
    
    start_color();
    use_default_colors();
    init_pair(COLOR_NORMAL, COLOR_GREEN, -1);
    init_pair(COLOR_WARN, COLOR_YELLOW, -1);
    init_pair(COLOR_CRIT, COLOR_RED, -1);
    init_pair(COLOR_INFO, COLOR_CYAN, -1);
    init_pair(COLOR_HEADER, COLOR_BLACK, COLOR_CYAN);
}

void cleanup_ncurses() {
    endwin();
}

void draw_ui() {
    erase();
    int h, w;
    getmaxyx(stdscr, h, w);
    
    // Header
    attron(COLOR_PAIR(COLOR_HEADER));
    mvprintw(0, 0, " sys-M_t - System Monitor & Fixer ");
    for(int i=32; i<w; i++) addch(' ');
    attroff(COLOR_PAIR(COLOR_HEADER));
    
    mvprintw(1, 0, "%s", status_msg);
    
    // Menu
    attron(A_BOLD);
    mvprintw(3, 2, "ACTIONS: [k] Kill PID  [r] Renice PID  [g] Gaming Mode  [c] Drop Caches  [q] Quit");
    attroff(A_BOLD);
    
    // Process List
    attron(COLOR_PAIR(COLOR_INFO));
    mvprintw(5, 2, "%-8s %-20s %-10s %-8s %-8s", "PID", "NAME", "USER", "CPU", "NICE");
    attroff(COLOR_PAIR(COLOR_INFO));
    
    pthread_mutex_lock(&data_lock);
    
    // Sort by CPU
    qsort(processes, process_count, sizeof(ProcessInfo), compare_cpu);
    
    for (int i = 0; i < h - 15 && i < process_count; i++) {
        ProcessInfo *p = &processes[i];
        int color = COLOR_NORMAL;
        // Since we are using raw ticks as metric, we can't easily threshold %
        // Just highlight top 3
        if (i < 3) color = COLOR_CRIT;
        else if (i < 10) color = COLOR_WARN;
        
        attron(COLOR_PAIR(color));
        mvprintw(6 + i, 2, "%-8d %-20.20s %-10.10s %-8.0f %-8d", 
                 p->pid, p->name, p->user, p->cpu_percent, p->nice_value);
        attroff(COLOR_PAIR(color));
    }
    
    pthread_mutex_unlock(&data_lock);
    
    // Log
    mvprintw(h-6, 2, "LOG:");
    for(int i=0; i<5; i++) {
        int idx = (log_idx + i) % 5;
        if (action_log[idx][0]) {
            mvprintw(h-5+i, 4, "%s", action_log[idx]);
        }
    }
    
    refresh();
}

void kill_process(int pid) {
    if (kill(pid, SIGKILL) == 0) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Killed PID %d", pid);
        log_action(msg);
    } else {
        char msg[64];
        snprintf(msg, sizeof(msg), "Failed to kill PID %d", pid);
        log_action(msg);
    }
}

void renice_process(int pid, int val) {
    if (setpriority(PRIO_PROCESS, pid, val) == 0) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Reniced PID %d to %d", pid, val);
        log_action(msg);
    } else {
        char msg[64];
        snprintf(msg, sizeof(msg), "Failed to renice PID %d", pid);
        log_action(msg);
    }
}

void drop_caches() {
    system("sync; echo 1 > /proc/sys/vm/drop_caches");
    log_action("Dropped system caches");
}

void perform_gaming_mode() {
    log_action("Activating Gaming Mode...");
    // Stop common services
    system("systemctl stop docker 2>/dev/null");
    system("systemctl stop snapd 2>/dev/null");
    system("pkill baloo_file");
    drop_caches();
    log_action("Gaming Mode Active: Services stopped, caches dropped.");
}

void handle_input() {
    int ch = getch();
    if (ch == ERR) return;
    
    if (ch == 'q') {
        running = 0;
    } else if (ch == 'c') {
        drop_caches();
    } else if (ch == 'g') {
        perform_gaming_mode();
    } else if (ch == 'k') {
        // Simple blocking input for PID
        nodelay(stdscr, FALSE);
        echo();
        mvprintw(2, 0, "Enter PID to KILL: ");
        int pid;
        scanw("%d", &pid);
        kill_process(pid);
        noecho();
        nodelay(stdscr, TRUE);
        move(2, 0); clrtoeol();
    } else if (ch == 'r') {
        nodelay(stdscr, FALSE);
        echo();
        mvprintw(2, 0, "Enter PID to RENICE: ");
        int pid;
        scanw("%d", &pid);
        renice_process(pid, 10);
        noecho();
        nodelay(stdscr, TRUE);
        move(2, 0); clrtoeol();
    }
}

int main() {
    init_ncurses();
    
    pthread_t tid;
    pthread_create(&tid, NULL, monitor_thread, NULL);
    
    while (running) {
        draw_ui();
        handle_input();
        usleep(100000); // 100ms UI update
    }
    
    cleanup_ncurses();
    pthread_join(tid, NULL);
    
    if (processes) free(processes);
    
    return 0;
}
