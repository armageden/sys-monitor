CC = gcc
CFLAGS = -Wall -Wextra -pthread
LDFLAGS = -lncurses
GTK_FLAGS = $(shell pkg-config --cflags --libs gtk+-3.0)

TARGET = sys-M_t
TARGET_GUI = sys-M_t_gui
SRC = sys-M_t.c
SRC_GUI = sys-M_t_gui.c

all: $(TARGET) $(TARGET_GUI)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $(TARGET) $(SRC) $(LDFLAGS)

$(TARGET_GUI): $(SRC_GUI)
	$(CC) $(CFLAGS) -o $(TARGET_GUI) $(SRC_GUI) $(GTK_FLAGS)

clean:
	rm -f $(TARGET) $(TARGET_GUI)

install: all
	install -m 755 $(TARGET_GUI) /usr/local/bin/
	install -m 755 sys-M_t_launcher /usr/local/bin/
	install -m 644 sys-M_t.desktop /usr/share/applications/
	update-desktop-database /usr/share/applications/

uninstall:
	rm -f /usr/local/bin/$(TARGET_GUI)
	rm -f /usr/local/bin/sys-M_t_launcher
	rm -f /usr/share/applications/sys-M_t.desktop
	update-desktop-database /usr/share/applications/
