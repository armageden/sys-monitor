# sys-M_t

**sys-M_t** is a lightweight, terminal-based system monitor and resource manager written in C. It provides a real-time dashboard of system processes and allows users to manage resources effectively.

## Features

-   **Real-time Monitoring**: View CPU usage and process details (PID, Name, User, CPU%, Nice).
-   **Process Management**:
    -   **Kill**: Terminate unresponsive processes.
    -   **Renice**: Adjust process priority to free up CPU for other tasks.
-   **Gaming Mode**: One-click optimization that stops common background services (Docker, Snapd, Baloo) and drops system caches to maximize performance for gaming.
-   **Cache Management**: Manually drop system caches to free up RAM.
-   **Lightweight**: Built with `ncurses` for minimal resource footprint.

## Installation

### Prerequisites
-   GCC compiler
-   `ncurses` library (usually `libncurses-dev` or `ncurses-devel`)

### Build
```bash
make
```

## Usage

Run the application with root privileges to enable full functionality (process management, gaming mode):

```bash
sudo ./sys-M_t
```

### Controls
-   `k`: Kill a process (enter PID)
-   `r`: Renice a process (enter PID)
-   `g`: Activate Gaming Mode
-   `c`: Drop Caches
### GUI Version
The project now includes a GTK3 GUI.

1.  Build:
    ```bash
    make
    ```
2.  Run:
    ```bash
    sudo ./sys-M_t_gui
    ```

### Installation (System Integration)
To install the application system-wide and add it to your application menu:

```bash
sudo make install
```

To uninstall:
```bash
sudo make uninstall
```

### Usage
Launch "sys-M_t System Monitor" from your application menu. It will prompt for your password (via `pkexec`) to run with necessary privileges.


