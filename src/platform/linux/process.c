#include "platform.h"
#include "common.h"
#include "signal_util.h"

_Static_assert(sizeof(struct linux_termios) <= PLATFORM_TERMINAL_STATE_CAPACITY, "PlatformTerminalState is too small");

static char **linux_env_entries;
static size_t linux_env_capacity;
static size_t linux_env_count;
static unsigned int linux_random_fd_plus_one;
static const char linux_exec_prefixes[][10] = { "./", "/bin/", "/usr/bin/" };

typedef struct {
    long tv_sec;
    long tv_usec;
} LinuxProcessTimeval;

typedef struct {
    LinuxProcessTimeval ru_utime;
    LinuxProcessTimeval ru_stime;
    long ru_maxrss;
    long ru_ixrss;
    long ru_idrss;
    long ru_isrss;
    long ru_minflt;
    long ru_majflt;
    long ru_nswap;
    long ru_inblock;
    long ru_oublock;
    long ru_msgsnd;
    long ru_msgrcv;
    long ru_nsignals;
    long ru_nvcsw;
    long ru_nivcsw;
} LinuxProcessRusage;

static unsigned long long linux_process_timeval_to_ns(const LinuxProcessTimeval *value) {
    return ((unsigned long long)value->tv_sec * 1000000000ULL) + ((unsigned long long)value->tv_usec * 1000ULL);
}

static int linux_path_has_slash(const char *path) {
    unsigned long i = 0;

    while (path[i] != '\0') {
        if (path[i] == '/') {
            return 1;
        }
        i += 1;
    }

    return 0;
}

static int linux_is_valid_env_name(const char *name) {
    size_t i = 0U;

    if (name == 0 || name[0] == '\0') {
        return 0;
    }
    if (!((name[0] >= 'A' && name[0] <= 'Z') ||
          (name[0] >= 'a' && name[0] <= 'z') ||
          name[0] == '_')) {
        return 0;
    }
    while (name[i] != '\0') {
        if (!((name[i] >= 'A' && name[i] <= 'Z') ||
              (name[i] >= 'a' && name[i] <= 'z') ||
              (name[i] >= '0' && name[i] <= '9') ||
              name[i] == '_')) {
            return 0;
        }
        i += 1U;
    }
    return 1;
}

static int linux_env_name_matches(const char *entry, const char *name) {
    size_t i = 0U;

    if (entry == 0 || name == 0) {
        return 0;
    }
    while (name[i] != '\0' && entry[i] == name[i]) {
        i += 1U;
    }
    return name[i] == '\0' && entry[i] == '=';
}

static char **linux_environment(void) {
    return linux_env_entries != 0 ? linux_env_entries : __newos_environ;
}

static size_t linux_environment_count(void) {
    if (linux_env_entries == 0) {
        while (__newos_environ[linux_env_count] != 0) linux_env_count++;
    }
    return linux_env_count;
}

/* One ownership byte per slot follows the pointer vector. */
static unsigned char *linux_env_owned(void) {
    return (unsigned char *)(linux_env_entries + linux_env_capacity);
}

static int linux_reserve_env(void) {
    char **entries;
    size_t capacity;
    unsigned char *owned;

    if (linux_env_count + 1U < linux_env_capacity) return 0;
    capacity = (linux_environment_count() + 2U) * 2U;
    entries = rt_malloc_array(capacity, sizeof(*entries) + 1U);
    if (entries == 0) return -1;
    owned = (unsigned char *)(entries + capacity);
    memcpy(entries, linux_environment(), (linux_env_count + 1U) * sizeof(*entries));
    if (linux_env_entries != 0) {
        memcpy(owned, linux_env_owned(), linux_env_count);
        rt_free(linux_env_entries);
    } else {
        rt_memset(owned, 0, linux_env_count);
    }
    linux_env_entries = entries;
    linux_env_capacity = capacity;
    return 0;
}

static int linux_find_env_index(const char *name) {
    size_t i;

    char **entries = linux_environment();
    for (i = 0U; entries[i] != 0; ++i) {
        if (linux_env_name_matches(entries[i], name)) {
            return (int)i;
        }
    }
    return -1;
}

static void linux_child_exit(int status) {
    linux_syscall1(LINUX_SYS_EXIT, status);
    for (;;) {
    }
}

static void linux_try_exec(const char *path, char *const argv[]) {
    linux_syscall3(LINUX_SYS_EXECVE, (long)path, (long)argv, (long)linux_environment());
}

typedef struct {
    char name[8];
    int value;
} LinuxSignalEntry;

static const LinuxSignalEntry LINUX_SIGNAL_TABLE[] = {
    { "HUP", LINUX_SIGHUP },
    { "INT", LINUX_SIGINT },
    { "QUIT", LINUX_SIGQUIT },
    { "ILL", LINUX_SIGILL },
    { "TRAP", LINUX_SIGTRAP },
    { "ABRT", LINUX_SIGABRT },
    { "BUS", LINUX_SIGBUS },
    { "FPE", LINUX_SIGFPE },
    { "KILL", LINUX_SIGKILL },
    { "USR1", LINUX_SIGUSR1 },
    { "SEGV", LINUX_SIGSEGV },
    { "USR2", LINUX_SIGUSR2 },
    { "PIPE", LINUX_SIGPIPE },
    { "ALRM", LINUX_SIGALRM },
    { "TERM", LINUX_SIGTERM },
    { "CHLD", LINUX_SIGCHLD },
    { "CONT", LINUX_SIGCONT },
    { "STOP", LINUX_SIGSTOP },
    { "TSTP", LINUX_SIGTSTP },
    { "TTIN", LINUX_SIGTTIN },
    { "TTOU", LINUX_SIGTTOU },
};

static int linux_set_signal_disposition(int signal_number, unsigned long handler) {
    struct linux_sigaction action;

    memset(&action, 0, sizeof(action));
    action.handler = handler;
    return linux_syscall4(LINUX_SYS_RT_SIGACTION,
                          signal_number,
                          (long)&action,
                          0,
                          (long)sizeof(action.mask)) < 0 ? -1 : 0;
}

static void linux_reset_child_signals(void) {
    (void)linux_set_signal_disposition(LINUX_SIGINT, LINUX_SIG_DFL);
    (void)linux_set_signal_disposition(LINUX_SIGQUIT, LINUX_SIG_DFL);
    (void)linux_set_signal_disposition(LINUX_SIGPIPE, LINUX_SIG_DFL);
}

static int linux_decode_wait_status(int status) {
    if ((status & 0x7f) == 0) {
        return (status >> 8) & 0xff;
    }
    return 128 + (status & 0x7f);
}

static void linux_close_child_fds(void) {
    long result = linux_syscall3(LINUX_SYS_CLOSE_RANGE, 3, ~0UL, 0);
    int fd;

    if (result >= 0) {
        return;
    }

    for (fd = 3; fd < 1024; ++fd) {
        (void)linux_syscall1(LINUX_SYS_CLOSE, fd);
    }
}

int platform_parse_signal_name(const char *text, int *signal_out) {
    unsigned long long numeric = 0;
    size_t i;

    if (text == 0 || signal_out == 0 || text[0] == '\0') {
        return -1;
    }

    if (rt_parse_uint(text, &numeric) == 0) {
        *signal_out = (int)numeric;
        return 0;
    }

    for (i = 0; i < sizeof(LINUX_SIGNAL_TABLE) / sizeof(LINUX_SIGNAL_TABLE[0]); ++i) {
        if (signal_name_matches(text, LINUX_SIGNAL_TABLE[i].name)) {
            *signal_out = LINUX_SIGNAL_TABLE[i].value;
            return 0;
        }
    }

    return -1;
}

const char *platform_signal_name(int signal_number) {
    size_t i;

    for (i = 0; i < sizeof(LINUX_SIGNAL_TABLE) / sizeof(LINUX_SIGNAL_TABLE[0]); ++i) {
        if (LINUX_SIGNAL_TABLE[i].value == signal_number) {
            return LINUX_SIGNAL_TABLE[i].name;
        }
    }

    return "UNKNOWN";
}

void platform_write_signal_list(int fd) {
    size_t i;

    for (i = 0; i < sizeof(LINUX_SIGNAL_TABLE) / sizeof(LINUX_SIGNAL_TABLE[0]); ++i) {
        if (i > 0) {
            (void)platform_write(fd, " ", 1U);
        }
        (void)platform_write(fd, LINUX_SIGNAL_TABLE[i].name, rt_strlen(LINUX_SIGNAL_TABLE[i].name));
    }
    (void)platform_write(fd, "\n", 1U);
}

const char *platform_getenv(const char *name) {
    int index;
    char *entry;

    if (!linux_is_valid_env_name(name)) {
        return 0;
    }
    index = linux_find_env_index(name);
    if (index < 0) {
        return 0;
    }
    entry = linux_environment()[index];
    while (*entry != '\0' && *entry != '=') {
        entry += 1;
    }
    return *entry == '=' ? entry + 1 : 0;
}

const char *platform_getenv_entry(size_t index) {
    return index < linux_environment_count() ? linux_environment()[index] : 0;
}

int platform_setenv(const char *name, const char *value, int overwrite) {
    int index;
    unsigned char *owned;
    size_t name_len;
    size_t value_len;
    char *entry;

    if (!linux_is_valid_env_name(name)) {
        return -1;
    }
    index = linux_find_env_index(name);
    if (index >= 0 && !overwrite) return 0;
    if (linux_reserve_env() != 0) return -1;
    owned = linux_env_owned();
    if (value == 0) value = "";
    name_len = rt_strlen(name);
    value_len = rt_strlen(value);
    entry = rt_malloc(name_len + value_len + 2U);
    if (entry == 0) return -1;
    memcpy(entry, name, name_len);
    entry[name_len] = '=';
    memcpy(entry + name_len + 1U, value, value_len + 1U);
    if (index < 0) {
        index = (int)linux_env_count++;
        linux_env_entries[linux_env_count] = 0;
    } else if (owned[index]) {
        rt_free(linux_env_entries[index]);
    }
    linux_env_entries[index] = entry;
    owned[index] = 1;
    return 0;
}

int platform_unsetenv(const char *name) {
    int index;
    unsigned char *owned;
    size_t i;

    if (!linux_is_valid_env_name(name)) {
        return -1;
    }
    index = linux_find_env_index(name);
    if (index < 0) {
        return 0;
    }
    if (linux_reserve_env() != 0) return -1;
    owned = linux_env_owned();
    if (owned[index]) rt_free(linux_env_entries[index]);
    for (i = (size_t)index; i + 1U < linux_env_count; ++i) {
        linux_env_entries[i] = linux_env_entries[i + 1U];
        owned[i] = owned[i + 1U];
    }
    linux_env_entries[--linux_env_count] = 0;
    return 0;
}

int platform_clearenv(void) {
    static char *empty[1];
    size_t i;
    if (linux_env_entries != 0) {
        for (i = 0U; i < linux_env_count; ++i) {
            if (linux_env_owned()[i]) rt_free(linux_env_entries[i]);
        }
        rt_free(linux_env_entries);
        linux_env_entries = 0;
        linux_env_capacity = 0U;
    }
    __newos_environ = empty;
    linux_env_count = 0U;
    return 0;
}

int platform_isatty(int fd) {
    struct linux_winsize winsize;

    return linux_syscall3(LINUX_SYS_IOCTL, fd, LINUX_TIOCGWINSZ, (long)&winsize) < 0 ? 0 : 1;
}

int platform_get_terminal_size(int fd, unsigned int *rows_out, unsigned int *columns_out) {
    struct linux_winsize winsize;

    if (linux_syscall3(LINUX_SYS_IOCTL, fd, LINUX_TIOCGWINSZ, (long)&winsize) < 0 ||
        (winsize.ws_row == 0U && winsize.ws_col == 0U)) {
        return -1;
    }

    if (rows_out != 0) {
        *rows_out = (unsigned int)winsize.ws_row;
    }
    if (columns_out != 0) {
        *columns_out = (unsigned int)winsize.ws_col;
    }

    return 0;
}

int platform_get_process_id(void) {
    long pid = linux_syscall0(LINUX_SYS_GETPID);
    return pid < 0 ? -1 : (int)pid;
}

long platform_read_kernel_log(char *buffer, size_t buffer_size, int clear_after_read) {
    long bytes;
    long action;

    if (buffer == 0 || buffer_size == 0U) {
        return -1;
    }

    action = clear_after_read ? 4 : 3;
    bytes = linux_syscall3(LINUX_SYS_SYSLOG, action, (long)buffer, (long)(buffer_size - 1U));
    if (bytes < 0) {
        return -1;
    }

    buffer[bytes] = '\0';
    return bytes;
}

int platform_clear_kernel_log(void) {
    return linux_syscall3(LINUX_SYS_SYSLOG, 5, 0, 0) < 0 ? -1 : 0;
}

int platform_set_console_log_level(int level) {
    return linux_syscall3(LINUX_SYS_SYSLOG, 8, 0, level) < 0 ? -1 : 0;
}

int platform_open_kernel_log_stream(void) {
    int fd = platform_open_read("/dev/kmsg");
    if (fd >= 0) {
        return fd;
    }
    return platform_open_read("/proc/kmsg");
}

int platform_open_kernel_log_writer(void) {
    return platform_open_append_existing("/dev/kmsg");
}

int platform_random_bytes(unsigned char *buffer, size_t count) {
    long fd;
    size_t offset = 0;

    if (buffer == 0 && count != 0U) {
        return -1;
    }
    if (count == 0U) {
        return 0;
    }

    while (offset < count) {
        long bytes = linux_syscall3(LINUX_SYS_GETRANDOM, (long)(buffer + offset), (long)(count - offset), 0);

        if (bytes == -LINUX_EINTR) {
            continue;
        }
        if (bytes == -LINUX_ENOSYS || bytes == -LINUX_EINVAL) {
            break;
        }
        if (bytes <= 0) {
            return -1;
        }
        offset += (size_t)bytes;
    }
    if (offset == count) {
        return 0;
    }

    fd = (long)linux_random_fd_plus_one - 1;
    if (fd < 0) {
        fd = linux_syscall4(LINUX_SYS_OPENAT, LINUX_AT_FDCWD, (long)"/dev/urandom", LINUX_O_RDONLY | LINUX_O_CLOEXEC, 0);
        if (fd < 0) {
            return -1;
        }
        linux_random_fd_plus_one = (unsigned int)fd + 1U;
    }

    while (offset < count) {
        long bytes = linux_syscall3(LINUX_SYS_READ, fd, (long)(buffer + offset), (long)(count - offset));
        if (bytes <= 0) {
            linux_syscall1(LINUX_SYS_CLOSE, fd);
            linux_random_fd_plus_one = 0;
            return -1;
        }
        offset += (size_t)bytes;
    }

    return 0;
}

int platform_terminal_get_mode(int fd, PlatformTerminalMode *mode_out) {
    struct linux_termios term;
    struct linux_winsize window_size;

    if (mode_out == 0) {
        return -1;
    }
    if (linux_syscall3(LINUX_SYS_IOCTL, fd, LINUX_TCGETS, (long)&term) < 0) {
        return -1;
    }

    memset(mode_out, 0, sizeof(*mode_out));
    mode_out->echo = (term.c_lflag & LINUX_ECHO) != 0U ? 1 : 0;
    mode_out->icanon = (term.c_lflag & LINUX_ICANON) != 0U ? 1 : 0;
    mode_out->isig = (term.c_lflag & LINUX_ISIG) != 0U ? 1 : 0;
    mode_out->ixon = (term.c_iflag & LINUX_IXON) != 0U ? 1 : 0;
    mode_out->opost = (term.c_oflag & LINUX_OPOST) != 0U ? 1 : 0;

    memset(&window_size, 0, sizeof(window_size));
    if (linux_syscall3(LINUX_SYS_IOCTL, fd, LINUX_TIOCGWINSZ, (long)&window_size) == 0) {
        mode_out->rows = (unsigned int)window_size.ws_row;
        mode_out->columns = (unsigned int)window_size.ws_col;
    }

    return 0;
}

int platform_terminal_set_mode(int fd, const PlatformTerminalMode *mode, unsigned int change_mask) {
    struct linux_termios term;

    if (mode == 0) {
        return -1;
    }

    if ((change_mask & (PLATFORM_TERMINAL_ECHO |
                        PLATFORM_TERMINAL_ICANON |
                        PLATFORM_TERMINAL_ISIG |
                        PLATFORM_TERMINAL_IXON |
                        PLATFORM_TERMINAL_OPOST)) != 0U) {
        if (linux_syscall3(LINUX_SYS_IOCTL, fd, LINUX_TCGETS, (long)&term) < 0) {
            return -1;
        }
        if ((change_mask & PLATFORM_TERMINAL_ECHO) != 0U) {
            term.c_lflag = mode->echo ? (term.c_lflag | LINUX_ECHO) : (term.c_lflag & ~LINUX_ECHO);
        }
        if ((change_mask & PLATFORM_TERMINAL_ICANON) != 0U) {
            term.c_lflag = mode->icanon ? (term.c_lflag | LINUX_ICANON) : (term.c_lflag & ~LINUX_ICANON);
        }
        if ((change_mask & PLATFORM_TERMINAL_ISIG) != 0U) {
            term.c_lflag = mode->isig ? (term.c_lflag | LINUX_ISIG) : (term.c_lflag & ~LINUX_ISIG);
        }
        if ((change_mask & PLATFORM_TERMINAL_IXON) != 0U) {
            term.c_iflag = mode->ixon ? (term.c_iflag | LINUX_IXON) : (term.c_iflag & ~LINUX_IXON);
        }
        if ((change_mask & PLATFORM_TERMINAL_OPOST) != 0U) {
            term.c_oflag = mode->opost ? (term.c_oflag | LINUX_OPOST) : (term.c_oflag & ~LINUX_OPOST);
        }
        if (linux_syscall3(LINUX_SYS_IOCTL, fd, LINUX_TCSETS, (long)&term) < 0) {
            return -1;
        }
    }

    if ((change_mask & (PLATFORM_TERMINAL_ROWS | PLATFORM_TERMINAL_COLUMNS)) != 0U) {
        struct linux_winsize window_size;

        memset(&window_size, 0, sizeof(window_size));
        if (linux_syscall3(LINUX_SYS_IOCTL, fd, LINUX_TIOCGWINSZ, (long)&window_size) < 0) {
            return -1;
        }
        if ((change_mask & PLATFORM_TERMINAL_ROWS) != 0U) {
            window_size.ws_row = (unsigned short)mode->rows;
        }
        if ((change_mask & PLATFORM_TERMINAL_COLUMNS) != 0U) {
            window_size.ws_col = (unsigned short)mode->columns;
        }
        if (linux_syscall3(LINUX_SYS_IOCTL, fd, LINUX_TIOCSWINSZ, (long)&window_size) < 0) {
            return -1;
        }
    }

    return 0;
}

int platform_terminal_enable_raw_mode(int fd, PlatformTerminalState *state_out) {
    struct linux_termios saved;
    struct linux_termios raw;

    if (state_out == 0) {
        return -1;
    }

    if (linux_syscall3(LINUX_SYS_IOCTL, fd, LINUX_TCGETS, (long)&saved) < 0) {
        return -1;
    }

    memset(state_out, 0, sizeof(*state_out));
    memcpy(state_out->bytes, &saved, sizeof(saved));

    raw = saved;
    raw.c_iflag &= ~(LINUX_BRKINT | LINUX_ICRNL | LINUX_INPCK | LINUX_ISTRIP | LINUX_IXON);
    raw.c_cflag |= LINUX_CS8;
    /* Keep ISIG enabled so Ctrl+C still interrupts interactive tools. */
    raw.c_lflag &= ~(LINUX_ECHO | LINUX_ICANON | LINUX_IEXTEN);
    raw.c_cc[LINUX_VMIN] = 1;
    raw.c_cc[LINUX_VTIME] = 0;

    return linux_syscall3(LINUX_SYS_IOCTL, fd, LINUX_TCSETS, (long)&raw) < 0 ? -1 : 0;
}

int platform_terminal_restore_mode(int fd, const PlatformTerminalState *state) {
    struct linux_termios saved;

    if (state == 0) {
        return -1;
    }

    memcpy(&saved, state->bytes, sizeof(saved));
    return linux_syscall3(LINUX_SYS_IOCTL, fd, LINUX_TCSETS, (long)&saved) < 0 ? -1 : 0;
}

int platform_create_pipe(int pipe_fds[2]) {
    return linux_syscall2(LINUX_SYS_PIPE2, (long)pipe_fds, LINUX_O_CLOEXEC) < 0 ? -1 : 0;
}

int platform_drop_privileges(const char *username, const char *groupname) {
    unsigned long long current_uid = (unsigned long long)linux_syscall1(LINUX_SYS_GETUID, 0);
    unsigned long long current_gid = (unsigned long long)linux_syscall1(LINUX_SYS_GETGID, 0);
    unsigned long long target_uid = current_uid;
    unsigned long long target_gid = current_gid;
    unsigned int lookup_gid = 0U;
    PlatformIdentity identity;

    if ((username == 0 || username[0] == '\0') && (groupname == 0 || groupname[0] == '\0')) {
        return 0;
    }

    if (groupname != 0 && groupname[0] != '\0') {
        if (platform_lookup_group(groupname, &lookup_gid) != 0) {
            return -1;
        }
        target_gid = (unsigned long long)lookup_gid;
    }

    if (username != 0 && username[0] != '\0') {
        if (platform_lookup_identity(username, &identity) != 0) {
            return -1;
        }
        target_uid = (unsigned long long)identity.uid;
        if (groupname == 0 || groupname[0] == '\0') {
            target_gid = (unsigned long long)identity.gid;
        }
    }

    if (current_uid == 0ULL) {
        (void)linux_syscall2(LINUX_SYS_SETGROUPS, 0, 0);
    }
    if (target_gid != current_gid) {
        if (linux_syscall1(LINUX_SYS_SETGID, (long)target_gid) < 0) {
            return -1;
        }
    }
    if (target_uid != current_uid) {
        if (linux_syscall1(LINUX_SYS_SETUID, (long)target_uid) < 0) {
            return -1;
        }
    }
    if ((unsigned long long)linux_syscall1(LINUX_SYS_GETUID, 0) != target_uid ||
        (unsigned long long)linux_syscall1(LINUX_SYS_GETGID, 0) != target_gid) {
        return -1;
    }

    return 0;
}

int platform_spawn_process_ex(
    char *const argv[],
    int stdin_fd,
    int stdout_fd,
    const char *input_path,
    const char *output_path,
    int output_append,
    const char *working_directory,
    const char *drop_user,
    const char *drop_group,
    int *pid_out
) {
    long pid;

    if (argv == 0 || argv[0] == 0 || pid_out == 0) {
        return -1;
    }

    pid = linux_syscall5(LINUX_SYS_CLONE, LINUX_SIGCHLD, 0, 0, 0, 0);
    if (pid < 0) {
        return -1;
    }

    if (pid == 0) {
        linux_reset_child_signals();

        if (working_directory != 0 && working_directory[0] != '\0') {
            if (linux_syscall1(LINUX_SYS_CHDIR, (long)working_directory) < 0) {
                linux_child_exit(126);
            }
        }
        if (platform_drop_privileges(drop_user, drop_group) != 0) {
            linux_child_exit(126);
        }

        if (input_path != 0) {
            long fd = linux_syscall4(LINUX_SYS_OPENAT, LINUX_AT_FDCWD, (long)input_path, LINUX_O_RDONLY, 0);
            if (fd < 0) {
                linux_child_exit(126);
            }
            if (fd != 0) {
                if (linux_syscall3(LINUX_SYS_DUP3, fd, 0, 0) < 0) {
                    linux_child_exit(126);
                }
                linux_syscall1(LINUX_SYS_CLOSE, fd);
            }
        } else if (stdin_fd >= 0 && stdin_fd != 0) {
            if (linux_syscall3(LINUX_SYS_DUP3, stdin_fd, 0, 0) < 0) {
                linux_child_exit(126);
            }
        }

        if (output_path != 0) {
            long flags = LINUX_O_WRONLY | LINUX_O_CREAT | (output_append ? LINUX_O_APPEND : LINUX_O_TRUNC);
            long fd = linux_syscall4(LINUX_SYS_OPENAT, LINUX_AT_FDCWD, (long)output_path, flags, 0644);
            if (fd < 0) {
                linux_child_exit(126);
            }
            if (fd != 1) {
                if (linux_syscall3(LINUX_SYS_DUP3, fd, 1, 0) < 0) {
                    linux_child_exit(126);
                }
                linux_syscall1(LINUX_SYS_CLOSE, fd);
            }
        } else if (stdout_fd >= 0 && stdout_fd != 1) {
            if (linux_syscall3(LINUX_SYS_DUP3, stdout_fd, 1, 0) < 0) {
                linux_child_exit(126);
            }
        }

        if (output_path != 0 || stdout_fd >= 0) {
            if (linux_syscall3(LINUX_SYS_DUP3, 1, 2, 0) < 0) {
                linux_child_exit(126);
            }
        }

        if (stdin_fd > 1) {
            linux_syscall1(LINUX_SYS_CLOSE, stdin_fd);
        }
        if (stdout_fd > 1) {
            linux_syscall1(LINUX_SYS_CLOSE, stdout_fd);
        }

        linux_close_child_fds();

        if (linux_path_has_slash(argv[0])) {
            linux_try_exec(argv[0], argv);
        } else {
            char candidate[512];
            unsigned long i;

            for (i = 0; i < sizeof(linux_exec_prefixes) / sizeof(linux_exec_prefixes[0]); ++i) {
                if (linux_join_path(linux_exec_prefixes[i], argv[0], candidate, sizeof(candidate)) == 0) {
                    linux_try_exec(candidate, argv);
                }
            }
        }

        linux_child_exit(127);
    }

    *pid_out = (int)pid;
    return 0;
}

int platform_spawn_process(
    char *const argv[],
    int stdin_fd,
    int stdout_fd,
    const char *input_path,
    const char *output_path,
    int output_append,
    int *pid_out
) {
    return platform_spawn_process_ex(argv, stdin_fd, stdout_fd, input_path, output_path, output_append, 0, 0, 0, pid_out);
}

#if defined(__x86_64__)
typedef struct {
    unsigned long r15, r14, r13, r12, rbp, rbx;
    unsigned long r11, r10, r9, r8, rax, rcx, rdx, rsi, rdi;
    unsigned long orig_rax, rip, cs, eflags, rsp, ss;
    unsigned long fs_base, gs_base, ds, es, fs, gs;
} LinuxUserRegs;

#define LINUX_PTRACE_TRACEME 0
#define LINUX_PTRACE_PEEKDATA 2
#define LINUX_PTRACE_PEEKUSER 3
#define LINUX_PTRACE_SYSCALL 24
#define LINUX_PTRACE_GETREGS 12
#define LINUX_PTRACE_SETOPTIONS 0x4200
#define LINUX_PTRACE_GETEVENTMSG 0x4201
#define LINUX_PTRACE_O_TRACESYSGOOD 1
#define LINUX_PTRACE_O_TRACEFORK 2
#define LINUX_PTRACE_O_TRACEVFORK 4
#define LINUX_PTRACE_O_TRACECLONE 8
#define LINUX_TRACE_DECODE_KIND_STRING 1U
#define LINUX_TRACE_DECODE_KIND_SOCKADDR 2U
#define LINUX_TRACE_DECODE_KIND_LIST 3U
#define LINUX_AF_INET 2U
#define LINUX_AF_INET6 10U
#define LINUX_POLLIN 0x0001U
#define LINUX_POLLPRI 0x0002U
#define LINUX_POLLOUT 0x0004U
#define LINUX_POLLERR 0x0008U
#define LINUX_POLLHUP 0x0010U
#define LINUX_POLLNVAL 0x0020U
#define LINUX_TRACE_MAX_PROCESSES 128U

typedef struct {
    unsigned short family;
    unsigned short port;
    unsigned char address[4];
    unsigned char zero[8];
} LinuxTraceSockaddrIn;

typedef struct {
    unsigned short family;
    unsigned short port;
    unsigned int flowinfo;
    unsigned char address[16];
    unsigned int scope_id;
} LinuxTraceSockaddrIn6;

typedef struct {
    int fd;
    short events;
    short revents;
} LinuxTracePollfd;

typedef struct {
    int pid;
    int in_syscall;
    int active;
} LinuxTraceProcessState;

static int linux_wait_for_trace(int pid, int *status_out) {
    return linux_syscall4(LINUX_SYS_WAIT4, pid, (long)status_out, 0, 0) < 0 ? -1 : 0;
}

static int linux_wait_for_any_trace(int *pid_out, int *status_out) {
    long pid = linux_syscall4(LINUX_SYS_WAIT4, -1, (long)status_out, 0, 0);
    if (pid < 0) return -1;
    *pid_out = (int)pid;
    return 0;
}

static int linux_trace_add_process(LinuxTraceProcessState *states, int pid) {
    size_t i;

    for (i = 0U; i < LINUX_TRACE_MAX_PROCESSES; ++i) {
        if (states[i].active && states[i].pid == pid) return (int)i;
    }
    for (i = 0U; i < LINUX_TRACE_MAX_PROCESSES; ++i) {
        if (!states[i].active) {
            states[i].pid = pid;
            states[i].in_syscall = 0;
            states[i].active = 1;
            return (int)i;
        }
    }
    return -1;
}

static int linux_trace_find_process(LinuxTraceProcessState *states, int pid) {
    size_t i;

    for (i = 0U; i < LINUX_TRACE_MAX_PROCESSES; ++i) {
        if (states[i].active && states[i].pid == pid) return (int)i;
    }
    return -1;
}

static int linux_trace_remove_process(LinuxTraceProcessState *states, int pid) {
    int index = linux_trace_find_process(states, pid);
    if (index < 0) return 0;
    states[index].active = 0;
    return 1;
}

static int linux_trace_active_processes(const LinuxTraceProcessState *states) {
    size_t i;
    int count = 0;

    for (i = 0U; i < LINUX_TRACE_MAX_PROCESSES; ++i) {
        if (states[i].active) count += 1;
    }
    return count;
}

static int linux_trace_set_options(int pid) {
    long options = LINUX_PTRACE_O_TRACESYSGOOD |
                   LINUX_PTRACE_O_TRACEFORK |
                   LINUX_PTRACE_O_TRACEVFORK |
                   LINUX_PTRACE_O_TRACECLONE;
    return linux_syscall4(LINUX_SYS_PTRACE, LINUX_PTRACE_SETOPTIONS, pid, 0, options) < 0 ? -1 : 0;
}

static int linux_trace_copy_child_bytes(int pid, unsigned long address, void *buffer, size_t size) {
    size_t offset = 0U;

    if (address == 0UL || buffer == 0) return -1;
    while (offset < size) {
        long word = 0;
        long rc = linux_syscall4(LINUX_SYS_PTRACE, LINUX_PTRACE_PEEKDATA, pid, (long)(address + offset), (long)&word);
        size_t chunk = sizeof(unsigned long);
        if (rc < 0) return -1;
        if (chunk > size - offset) chunk = size - offset;
        memcpy((char *)buffer + offset, &word, chunk);
        offset += chunk;
    }
    return 0;
}

static void linux_trace_append_char(PlatformSyscallEvent *event, char ch) {
    size_t length = event->decoded_length;
    if (length + 1U >= sizeof(event->decoded)) {
        event->decoded_truncated = 1U;
        return;
    }
    event->decoded[length++] = ch;
    event->decoded[length] = '\0';
    event->decoded_length = (unsigned int)length;
}

static void linux_trace_append_cstr(PlatformSyscallEvent *event, const char *text) {
    while (text != 0 && *text != '\0') {
        linux_trace_append_char(event, *text++);
    }
}

static void linux_trace_append_uint(PlatformSyscallEvent *event, unsigned long long value) {
    char digits[32];
    size_t count = 0U;
    if (value == 0ULL) {
        linux_trace_append_char(event, '0');
        return;
    }
    while (value != 0ULL && count < sizeof(digits)) {
        digits[count++] = (char)('0' + (value % 10ULL));
        value /= 10ULL;
    }
    while (count > 0U) linux_trace_append_char(event, digits[--count]);
}

static void linux_trace_append_hex(PlatformSyscallEvent *event, unsigned long long value) {
    static const char hex[] = "0123456789abcdef";
    char digits[32];
    size_t count = 0U;
    linux_trace_append_cstr(event, "0x");
    if (value == 0ULL) {
        linux_trace_append_char(event, '0');
        return;
    }
    while (value != 0ULL && count < sizeof(digits)) {
        digits[count++] = hex[value & 0xfULL];
        value >>= 4U;
    }
    while (count > 0U) linux_trace_append_char(event, digits[--count]);
}

static unsigned short linux_trace_ntohs(unsigned short value) {
    return (unsigned short)(((value & 0x00ffU) << 8) | ((value & 0xff00U) >> 8));
}

static void linux_trace_append_ipv4(PlatformSyscallEvent *event, const unsigned char bytes[4]) {
    size_t i;
    for (i = 0U; i < 4U; ++i) {
        if (i != 0U) linux_trace_append_char(event, '.');
        linux_trace_append_uint(event, bytes[i]);
    }
}

static void linux_trace_append_ipv6_group(PlatformSyscallEvent *event, unsigned int value) {
    static const char hex[] = "0123456789abcdef";
    unsigned int shift = 12U;
    int started = 0;

    while (shift <= 12U) {
        unsigned int nibble = (value >> shift) & 0x0fU;
        if (nibble != 0U || started || shift == 0U) {
            linux_trace_append_char(event, hex[nibble]);
            started = 1;
        }
        if (shift == 0U) break;
        shift -= 4U;
    }
}

static void linux_trace_append_ipv6(PlatformSyscallEvent *event, const unsigned char bytes[16]) {
    unsigned short groups[8];
    int best_start = -1;
    int best_length = 0;
    int i;

    for (i = 0; i < 8; ++i) groups[i] = (unsigned short)(((unsigned int)bytes[i * 2] << 8) | (unsigned int)bytes[i * 2 + 1]);
    for (i = 0; i < 8;) {
        int start = i;
        int length = 0;
        while (i < 8 && groups[i] == 0U) { length += 1; i += 1; }
        if (length >= 2 && length > best_length) { best_start = start; best_length = length; }
        if (length == 0) i += 1;
    }
    for (i = 0; i < 8; ++i) {
        if (i == best_start) {
            linux_trace_append_cstr(event, "::");
            i += best_length - 1;
            continue;
        }
        if (i > 0 && event->decoded_length > 0U && event->decoded[event->decoded_length - 1U] != ':') linux_trace_append_char(event, ':');
        linux_trace_append_ipv6_group(event, groups[i]);
    }
}

static void linux_trace_decode_sockaddr(int pid, PlatformSyscallEvent *event, unsigned int arg_index) {
    unsigned long address;
    unsigned short family = 0U;

    if (event == 0 || arg_index >= 6U) return;
    address = (unsigned long)event->args[arg_index];
    if (address == 0UL || linux_trace_copy_child_bytes(pid, address, &family, sizeof(family)) != 0) return;
    if (family == LINUX_AF_INET) {
        LinuxTraceSockaddrIn in;
        if (linux_trace_copy_child_bytes(pid, address, &in, sizeof(in)) != 0) return;
        event->decoded_arg = arg_index;
        event->decoded_kind = LINUX_TRACE_DECODE_KIND_SOCKADDR;
        event->decoded_length = 0U;
        event->decoded_truncated = 0U;
        event->decoded[0] = '\0';
        linux_trace_append_ipv4(event, in.address);
        linux_trace_append_char(event, ':');
        linux_trace_append_uint(event, linux_trace_ntohs(in.port));
    } else if (family == LINUX_AF_INET6) {
        LinuxTraceSockaddrIn6 in6;
        if (linux_trace_copy_child_bytes(pid, address, &in6, sizeof(in6)) != 0) return;
        event->decoded_arg = arg_index;
        event->decoded_kind = LINUX_TRACE_DECODE_KIND_SOCKADDR;
        event->decoded_length = 0U;
        event->decoded_truncated = 0U;
        event->decoded[0] = '\0';
        linux_trace_append_char(event, '[');
        linux_trace_append_ipv6(event, in6.address);
        linux_trace_append_cstr(event, "]:");
        linux_trace_append_uint(event, linux_trace_ntohs(in6.port));
        if (in6.scope_id != 0U) {
            linux_trace_append_cstr(event, "%scope=");
            linux_trace_append_uint(event, in6.scope_id);
        }
    } else {
        event->decoded_arg = arg_index;
        event->decoded_kind = LINUX_TRACE_DECODE_KIND_SOCKADDR;
        event->decoded_length = 0U;
        event->decoded_truncated = 0U;
        event->decoded[0] = '\0';
        linux_trace_append_cstr(event, "sa_family=");
        linux_trace_append_uint(event, family);
    }
}

static int linux_trace_append_poll_events(PlatformSyscallEvent *event, short value) {
    unsigned int remaining = (unsigned int)(unsigned short)value;
    int wrote = 0;
#define LINUX_TRACE_POLL_FLAG(bit, name) do { \
    if ((remaining & (bit)) != 0U) { \
        if (wrote) linux_trace_append_char(event, '|'); \
        linux_trace_append_cstr(event, (name)); \
        wrote = 1; \
        remaining &= ~(bit); \
    } \
} while (0)
    LINUX_TRACE_POLL_FLAG(LINUX_POLLIN, "POLLIN");
    LINUX_TRACE_POLL_FLAG(LINUX_POLLPRI, "POLLPRI");
    LINUX_TRACE_POLL_FLAG(LINUX_POLLOUT, "POLLOUT");
    LINUX_TRACE_POLL_FLAG(LINUX_POLLERR, "POLLERR");
    LINUX_TRACE_POLL_FLAG(LINUX_POLLHUP, "POLLHUP");
    LINUX_TRACE_POLL_FLAG(LINUX_POLLNVAL, "POLLNVAL");
#undef LINUX_TRACE_POLL_FLAG
    if (!wrote || remaining != 0U) {
        if (wrote) linux_trace_append_char(event, '|');
        linux_trace_append_hex(event, remaining);
    }
    return 0;
}

static void linux_trace_decode_pollfds(int pid, PlatformSyscallEvent *event, unsigned int arg_index, unsigned long count) {
    unsigned long address;
    unsigned long index;
    unsigned long limit;

    if (event == 0 || arg_index >= 6U) return;
    address = (unsigned long)event->args[arg_index];
    if (address == 0UL) return;
    limit = count > 4UL ? 4UL : count;
    event->decoded_arg = arg_index;
    event->decoded_kind = LINUX_TRACE_DECODE_KIND_LIST;
    event->decoded_length = 0U;
    event->decoded_truncated = count > limit ? 1U : 0U;
    event->decoded[0] = '\0';
    linux_trace_append_char(event, '[');
    for (index = 0UL; index < limit; ++index) {
        LinuxTracePollfd pollfd;
        if (linux_trace_copy_child_bytes(pid, address + index * sizeof(pollfd), &pollfd, sizeof(pollfd)) != 0) {
            event->decoded_truncated = 1U;
            break;
        }
        if (index != 0UL) linux_trace_append_char(event, ',');
        linux_trace_append_cstr(event, "{fd=");
        linux_trace_append_uint(event, (unsigned int)pollfd.fd);
        linux_trace_append_cstr(event, ",events=");
        linux_trace_append_poll_events(event, pollfd.events);
        linux_trace_append_char(event, '}');
    }
    linux_trace_append_char(event, ']');
}

static void linux_trace_copy_child_string(int pid, PlatformSyscallEvent *event, unsigned int arg_index) {
    unsigned long address;
    size_t out = 0U;
    size_t offset = 0U;

    if (event == 0 || arg_index >= 6U) return;
    address = (unsigned long)event->args[arg_index];
    if (address == 0UL) return;
    while (out < sizeof(event->decoded)) {
        long word = 0;
        long rc = linux_syscall4(LINUX_SYS_PTRACE, LINUX_PTRACE_PEEKDATA, pid, (long)(address + offset), (long)&word);
        unsigned long value = (unsigned long)word;
        size_t byte_index;

        if (rc < 0) {
            if (out == 0U) return;
            break;
        }
        for (byte_index = 0U; byte_index < sizeof(unsigned long) && out < sizeof(event->decoded); ++byte_index) {
            char ch = (char)((value >> (byte_index * 8U)) & 0xffU);

            if (ch == '\0') {
                event->decoded_arg = arg_index;
                event->decoded_kind = LINUX_TRACE_DECODE_KIND_STRING;
                event->decoded_length = (unsigned int)out;
                event->decoded_truncated = 0U;
                return;
            }
            event->decoded[out++] = ch;
        }
        offset += sizeof(unsigned long);
    }
    event->decoded_arg = arg_index;
    event->decoded_kind = LINUX_TRACE_DECODE_KIND_STRING;
    event->decoded_length = (unsigned int)out;
    event->decoded_truncated = 1U;
}

static void linux_trace_decode_entry(int pid, PlatformSyscallEvent *event) {
    if (event == 0) return;
    if (!event->entering) {
        switch (event->number) {
            case LINUX_SYS_ACCEPT:
            case LINUX_SYS_ACCEPT4:
            case 51:
            case 52:
                if (event->result >= 0) linux_trace_decode_sockaddr(pid, event, 1U);
                break;
            default:
                break;
        }
        return;
    }
    switch (event->number) {
        case 2:
        case 4:
        case 6:
        case 21:
        case 59:
        case 76:
        case 80:
        case 83:
        case 84:
        case 85:
        case 86:
        case 87:
        case 88:
        case 89:
        case 90:
        case 137:
        case LINUX_SYS_SYMLINKAT:
            linux_trace_copy_child_string(pid, event, 0U);
            break;
        case LINUX_SYS_OPENAT:
        case LINUX_SYS_NEWFSTATAT:
        case LINUX_SYS_UNLINKAT:
        case LINUX_SYS_READLINKAT:
            linux_trace_copy_child_string(pid, event, 1U);
            break;
        case LINUX_SYS_MKDIRAT:
        case LINUX_SYS_MKNODAT:
        case LINUX_SYS_FCHOWNAT:
        case LINUX_SYS_RENAMEAT:
        case LINUX_SYS_LINKAT:
        case LINUX_SYS_FCHMODAT:
        case LINUX_SYS_UTIMENSAT:
            linux_trace_copy_child_string(pid, event, 1U);
            break;
        case LINUX_SYS_CONNECT:
        case LINUX_SYS_BIND:
            linux_trace_decode_sockaddr(pid, event, 1U);
            break;
        case LINUX_SYS_SENDTO:
            linux_trace_decode_sockaddr(pid, event, 4U);
            break;
        case LINUX_SYS_POLL:
        case LINUX_SYS_PPOLL:
            linux_trace_decode_pollfds(pid, event, 0U, (unsigned long)event->args[1]);
            break;
        default:
            break;
    }
}

int platform_trace_syscalls(char *const argv[], PlatformSyscallTraceCallback callback, void *user_data, int *exit_status_out) {
    long pid;
    int root_pid;
    int status = 0;
    int current_pid;
    int root_exit_status = 1;
    LinuxTraceProcessState states[LINUX_TRACE_MAX_PROCESSES];
    PlatformSyscallEvent event;

    if (argv == 0 || argv[0] == 0 || callback == 0) return -1;
    rt_memset(states, 0, sizeof(states));
    pid = linux_syscall5(LINUX_SYS_CLONE, LINUX_SIGCHLD, 0, 0, 0, 0);
    if (pid < 0) return -1;
    root_pid = (int)pid;
    if (pid == 0) {
        (void)linux_syscall4(LINUX_SYS_PTRACE, LINUX_PTRACE_TRACEME, 0, 0, 0);
        (void)linux_syscall2(LINUX_SYS_KILL, linux_syscall0(LINUX_SYS_GETPID), LINUX_SIGSTOP);
        linux_reset_child_signals();
        if (linux_path_has_slash(argv[0])) {
            linux_try_exec(argv[0], argv);
        } else {
            char candidate[512];
            unsigned long i;
            for (i = 0; i < sizeof(linux_exec_prefixes) / sizeof(linux_exec_prefixes[0]); ++i) {
                if (linux_join_path(linux_exec_prefixes[i], argv[0], candidate, sizeof(candidate)) == 0) {
                    linux_try_exec(candidate, argv);
                }
            }
        }
        linux_child_exit(127);
    }
    if (linux_wait_for_trace((int)pid, &status) != 0) return -1;
    if (linux_trace_add_process(states, (int)pid) < 0) return -1;
    (void)linux_trace_set_options((int)pid);
    if (linux_syscall4(LINUX_SYS_PTRACE, LINUX_PTRACE_SYSCALL, (int)pid, 0, 0) < 0) return -1;
    for (;;) {
        LinuxUserRegs regs;
        int sig;
        int state_index;

        if (linux_wait_for_any_trace(&current_pid, &status) != 0) {
            if (exit_status_out != 0) *exit_status_out = root_exit_status;
            return 0;
        }
        if ((status & 0x7f) == 0) {
            if (current_pid == root_pid) root_exit_status = (status >> 8) & 0xff;
            (void)linux_trace_remove_process(states, current_pid);
            if (linux_trace_active_processes(states) == 0) {
                if (exit_status_out != 0) *exit_status_out = root_exit_status;
                return 0;
            }
            continue;
        }
        if ((status & 0xff) != 0x7f) {
            if (current_pid == root_pid) root_exit_status = linux_decode_wait_status(status);
            (void)linux_trace_remove_process(states, current_pid);
            if (linux_trace_active_processes(states) == 0) {
                if (exit_status_out != 0) *exit_status_out = root_exit_status;
                return 0;
            }
            continue;
        }
        sig = (status >> 8) & 0xff;
        state_index = linux_trace_find_process(states, current_pid);
        if (state_index < 0) {
            state_index = linux_trace_add_process(states, current_pid);
            if (state_index < 0) return -1;
            (void)linux_trace_set_options(current_pid);
        }
        if (sig == LINUX_SIGTRAP && ((unsigned int)status >> 16U) != 0U) {
            unsigned long new_pid = 0UL;
            unsigned int event_code = (unsigned int)status >> 16U;
            if (event_code == 1U || event_code == 2U || event_code == 3U) {
                if (linux_syscall4(LINUX_SYS_PTRACE, LINUX_PTRACE_GETEVENTMSG, current_pid, 0, (long)&new_pid) >= 0 && new_pid != 0UL) {
                    (void)linux_trace_add_process(states, (int)new_pid);
                    (void)linux_trace_set_options((int)new_pid);
                }
            }
            if (linux_syscall4(LINUX_SYS_PTRACE, LINUX_PTRACE_SYSCALL, current_pid, 0, 0) < 0) return -1;
            continue;
        }
        if (sig != (LINUX_SIGTRAP | 0x80)) {
            (void)linux_trace_set_options(current_pid);
            if (linux_syscall4(LINUX_SYS_PTRACE, LINUX_PTRACE_SYSCALL, current_pid, 0, 0) < 0) return -1;
            continue;
        }
        if (linux_syscall4(LINUX_SYS_PTRACE, LINUX_PTRACE_GETREGS, current_pid, 0, (long)&regs) < 0) return -1;
        rt_memset(&event, 0, sizeof(event));
        event.entering = !states[state_index].in_syscall;
        event.pid = current_pid;
        event.timestamp_ns = platform_get_monotonic_time_ns();
        event.number = (long)regs.orig_rax;
        event.args[0] = (long)regs.rdi;
        event.args[1] = (long)regs.rsi;
        event.args[2] = (long)regs.rdx;
        event.args[3] = (long)regs.r10;
        event.args[4] = (long)regs.r8;
        event.args[5] = (long)regs.r9;
        event.result = (long)regs.rax;
        linux_trace_decode_entry(current_pid, &event);
        if (callback(&event, user_data) != 0) return -1;
        states[state_index].in_syscall = !states[state_index].in_syscall;
        if (linux_syscall4(LINUX_SYS_PTRACE, LINUX_PTRACE_SYSCALL, current_pid, 0, 0) < 0) return -1;
    }
}
#else
int platform_trace_syscalls(char *const argv[], PlatformSyscallTraceCallback callback, void *user_data, int *exit_status_out) {
    (void)argv;
    (void)callback;
    (void)user_data;
    if (exit_status_out != 0) *exit_status_out = 1;
    return -1;
}
#endif

int platform_send_signal(int pid, int signal_number) {
    return linux_syscall2(LINUX_SYS_KILL, pid, signal_number) < 0 ? -1 : 0;
}

int platform_ignore_signal(int signal_number) {
    return linux_set_signal_disposition(signal_number, LINUX_SIG_IGN);
}

int platform_set_signal_handler(int number, void (*handler)(int)) {
    struct linux_sigaction action = {0};
    action.handler = (unsigned long)handler;
    action.flags = 0x10000000UL; /* SA_RESTART */
#ifdef LINUX_SA_RESTORER
    action.flags |= LINUX_SA_RESTORER;
    action.restorer = (unsigned long)linux_signal_return;
#endif
    return linux_syscall4(LINUX_SYS_RT_SIGACTION, number, (long)&action, 0, sizeof(action.mask)) < 0 ? -1 : 0;
}

int platform_fork_process(void) {
    long pid = linux_syscall5(LINUX_SYS_CLONE, LINUX_SIGCHLD, 0, 0, 0, 0);
    return pid < 0 ? -1 : (int)pid;
}
void platform_exit_child(int status) { linux_child_exit(status); }
int platform_exec_process(char *const argv[]) {
    /* An unsuccessful shell exec must leave its saved redirections intact. */
    if (linux_syscall3(LINUX_SYS_CLOSE_RANGE, 3, ~0UL, LINUX_CLOSE_RANGE_CLOEXEC) < 0) {
        for (int fd = 3; fd < 1024; ++fd) (void)linux_mark_fd_cloexec(fd);
    }
    linux_try_exec(argv[0], argv);
    return -1;
}
int platform_save_fd(int fd) {
    return (int)linux_syscall3(LINUX_SYS_FCNTL, fd, 1030, 3); /* F_DUPFD_CLOEXEC */
}
int platform_replace_fd(int source, int target) {
    return source == target ? target : (int)linux_syscall3(LINUX_SYS_DUP3, source, target, 0);
}
int platform_stack_limit(int set, unsigned long long *bytes) {
    unsigned long long limit[2];
    if (linux_syscall4(LINUX_SYS_PRLIMIT64, 0, 3, 0, (long)limit) < 0) return -1;
    if (set) {
        limit[0] = *bytes;
        return linux_syscall4(LINUX_SYS_PRLIMIT64, 0, 3, (long)limit, 0) < 0 ? -1 : 0;
    }
    *bytes = limit[0];
    return 0;
}

int platform_shutdown_system(int action) {
    unsigned long command = LINUX_REBOOT_CMD_POWER_OFF;

    if (action == PLATFORM_SHUTDOWN_REBOOT) {
        command = LINUX_REBOOT_CMD_RESTART;
    } else if (action == PLATFORM_SHUTDOWN_HALT) {
        command = LINUX_REBOOT_CMD_HALT;
    }

    (void)platform_sync_all();
    return linux_syscall4(LINUX_SYS_REBOOT,
                          LINUX_REBOOT_MAGIC1,
                          LINUX_REBOOT_MAGIC2,
                          command,
                          0) < 0 ? -1 : 0;
}

int platform_wait_process_usage(int pid, int *exit_status_out, PlatformProcessUsage *usage_out) {
    int status = 0;
    LinuxProcessRusage usage;
    long result;

    if (exit_status_out == 0) {
        return -1;
    }

    do {
        result = linux_syscall4(LINUX_SYS_WAIT4, pid, (long)&status, 0, (long)&usage);
    } while (result == -LINUX_EINTR);
    if (result < 0) {
        return -1;
    }

    *exit_status_out = linux_decode_wait_status(status);
    if (usage_out != 0) {
        rt_memset(usage_out, 0, sizeof(*usage_out));
        usage_out->user_time_ns = linux_process_timeval_to_ns(&usage.ru_utime);
        usage_out->system_time_ns = linux_process_timeval_to_ns(&usage.ru_stime);
        usage_out->minor_faults = usage.ru_minflt < 0 ? 0ULL : (unsigned long long)usage.ru_minflt;
        usage_out->major_faults = usage.ru_majflt < 0 ? 0ULL : (unsigned long long)usage.ru_majflt;
        usage_out->voluntary_context_switches = usage.ru_nvcsw < 0 ? 0ULL : (unsigned long long)usage.ru_nvcsw;
        usage_out->involuntary_context_switches = usage.ru_nivcsw < 0 ? 0ULL : (unsigned long long)usage.ru_nivcsw;
        usage_out->migrations = 0ULL;
        usage_out->peak_rss_kb = usage.ru_maxrss > 0 ? (unsigned long long)usage.ru_maxrss : 0;
    }
    return 0;
}

int platform_wait_process(int pid, int *exit_status_out) {
    return platform_wait_process_usage(pid, exit_status_out, 0);
}

int platform_wait_any_process(int *exit_status_out) {
    int status;
    long pid;
    do {
        pid = linux_syscall4(LINUX_SYS_WAIT4, -1, (long)&status, 0, 0);
    } while (pid == -LINUX_EINTR);
    if (pid < 0) return -1;
    *exit_status_out = linux_decode_wait_status(status);
    return (int)pid;
}

int platform_poll_process_exit(int pid, int *finished_out, int *exit_status_out) {
    int status = 0;
    long waited;

    if (finished_out == 0 || exit_status_out == 0) {
        return -1;
    }

    do {
        waited = linux_syscall4(LINUX_SYS_WAIT4, pid, (long)&status, LINUX_WNOHANG, 0);
    } while (waited == -LINUX_EINTR);
    if (waited == 0) {
        *finished_out = 0;
        *exit_status_out = 0;
        return 0;
    }
    if (waited < 0) {
        return -1;
    }

    *finished_out = 1;
    *exit_status_out = linux_decode_wait_status(status);
    return 0;
}

int platform_wait_process_timeout(
    int pid,
    unsigned long long timeout_milliseconds,
    unsigned long long kill_after_milliseconds,
    int signal_number,
    int preserve_status,
    int *exit_status_out
) {
    unsigned long long elapsed = 0;
    unsigned long long after_signal = 0;
    int timed_out = 0;
    unsigned long long poll_milliseconds = 1ULL;

    if (exit_status_out == 0) {
        return -1;
    }

    for (;;) {
        int status = 0;
        long waited;

        do {
            waited = linux_syscall4(LINUX_SYS_WAIT4, pid, (long)&status, LINUX_WNOHANG, 0);
        } while (waited == -LINUX_EINTR);

        if (waited == pid) {
            *exit_status_out = (timed_out && !preserve_status) ? 124 : linux_decode_wait_status(status);
            return 0;
        }

        if (waited < 0) {
            return -1;
        }

        if (!timed_out && elapsed >= timeout_milliseconds) {
            (void)platform_send_signal(pid, signal_number);
            timed_out = 1;
            after_signal = 0;
            poll_milliseconds = 1ULL;
        } else if (timed_out && kill_after_milliseconds > 0 && after_signal >= kill_after_milliseconds) {
            (void)platform_send_signal(pid, LINUX_SIGKILL);
            kill_after_milliseconds = 0;
            poll_milliseconds = 1ULL;
        }

        {
            unsigned long long sleep_for = poll_milliseconds;

            if (!timed_out && elapsed < timeout_milliseconds && timeout_milliseconds - elapsed < sleep_for) {
                sleep_for = timeout_milliseconds - elapsed;
            } else if (timed_out && kill_after_milliseconds > 0 &&
                       after_signal < kill_after_milliseconds &&
                       kill_after_milliseconds - after_signal < sleep_for) {
                sleep_for = kill_after_milliseconds - after_signal;
            }

            if (sleep_for == 0ULL) {
                sleep_for = 1ULL;
            }
            if (platform_sleep_milliseconds(sleep_for) != 0) {
                return -1;
            }
            if (poll_milliseconds < 32ULL) poll_milliseconds *= 2ULL;

            if (!timed_out) {
                elapsed += sleep_for;
            } else {
                after_signal += sleep_for;
            }
        }
    }
}

static void linux_lookup_username(unsigned int uid, char *buffer, size_t buffer_size) {
    char passwd_buf[4096];
    long passwd_fd;
    long bytes;
    size_t i;

    linux_unsigned_to_string((unsigned long long)uid, buffer, buffer_size);

    passwd_fd = linux_syscall4(LINUX_SYS_OPENAT, LINUX_AT_FDCWD, (long)"/etc/passwd", LINUX_O_RDONLY, 0);
    if (passwd_fd < 0) {
        return;
    }
    bytes = linux_syscall3(LINUX_SYS_READ, passwd_fd, (long)passwd_buf, (long)(sizeof(passwd_buf) - 1));
    linux_syscall1(LINUX_SYS_CLOSE, passwd_fd);
    if (bytes <= 0) {
        return;
    }
    passwd_buf[bytes] = '\0';

    i = 0;
    while (i < (size_t)bytes) {
        const char *line = passwd_buf + i;
        const char *p = line;
        size_t name_len;
        unsigned long long file_uid;

        while (i < (size_t)bytes && passwd_buf[i] != '\n') {
            i++;
        }
        passwd_buf[i] = '\0';
        i++;

        while (*p && *p != ':') p++;
        if (!*p) continue;
        name_len = (size_t)(p - line);
        p++;
        while (*p && *p != ':') p++;
        if (!*p) continue;
        p++;
        file_uid = 0;
        while (*p >= '0' && *p <= '9') {
            file_uid = file_uid * 10 + (unsigned long long)(*p - '0');
            p++;
        }
        if (file_uid == (unsigned long long)uid && *p == ':' && name_len > 0 && name_len < buffer_size) {
            memcpy(buffer, line, name_len);
            buffer[name_len] = '\0';
            return;
        }
    }
}

static int linux_parse_status_uint_token(const char *text, unsigned long long *value_out) {
    char token[32];
    size_t used = 0U;

    if (text == 0 || value_out == 0) {
        return -1;
    }
    while (*text == ' ' || *text == '\t') {
        text += 1;
    }
    while (*text >= '0' && *text <= '9') {
        if (used + 1U >= sizeof(token)) {
            return -1;
        }
        token[used++] = *text++;
    }
    token[used] = '\0';
    return used == 0U ? -1 : rt_parse_uint(token, value_out);
}

static void linux_load_process_status(const char *status_path, PlatformProcessEntry *entry) {
    char buf[2048];
    long status_fd;
    long bytes;
    size_t i;

    status_fd = linux_syscall4(LINUX_SYS_OPENAT, LINUX_AT_FDCWD, (long)status_path, LINUX_O_RDONLY, 0);
    if (status_fd < 0) {
        return;
    }
    bytes = linux_syscall3(LINUX_SYS_READ, status_fd, (long)buf, (long)(sizeof(buf) - 1));
    linux_syscall1(LINUX_SYS_CLOSE, status_fd);
    if (bytes <= 0) {
        return;
    }
    buf[bytes] = '\0';

    i = 0;
    while (i < (size_t)bytes) {
        const char *line = buf + i;
        const char *p;
        size_t j = i;

        while (j < (size_t)bytes && buf[j] != '\n') {
            j++;
        }
        buf[j] = '\0';

        if (rt_strncmp(line, "Name:", 5) == 0) {
            p = line + 5;
            while (*p == ' ' || *p == '\t') p++;
            linux_copy_string(entry->name, sizeof(entry->name), p);
        } else if (rt_strncmp(line, "State:", 6) == 0) {
            char state_buf[16];
            size_t k = 0;
            p = line + 6;
            while (*p == ' ' || *p == '\t') p++;
            while (*p && *p != ' ' && *p != '\t' && k < sizeof(state_buf) - 1) {
                state_buf[k++] = *p++;
            }
            state_buf[k] = '\0';
            linux_copy_string(entry->state, sizeof(entry->state), state_buf);
        } else if (rt_strncmp(line, "PPid:", 5) == 0) {
            unsigned long long ppid = 0;
            p = line + 5;
            (void)linux_parse_status_uint_token(p, &ppid);
            entry->ppid = (int)ppid;
        } else if (rt_strncmp(line, "Uid:", 4) == 0) {
            unsigned long long uid = 0;
            p = line + 4;
            (void)linux_parse_status_uint_token(p, &uid);
            entry->uid = (unsigned int)uid;
            linux_lookup_username(entry->uid, entry->user, sizeof(entry->user));
        } else if (rt_strncmp(line, "VmRSS:", 6) == 0) {
            unsigned long long rss = 0;
            p = line + 6;
            (void)linux_parse_status_uint_token(p, &rss);
            entry->rss_kb = rss;
        }

        i = j + 1;
    }
}

int platform_list_processes(PlatformProcessEntry *entries_out, size_t entry_capacity, size_t *count_out) {
    long fd;
    size_t count = 0;
    char buffer[4096];

    if (entries_out == 0 || count_out == 0) {
        return -1;
    }

    fd = linux_syscall4(LINUX_SYS_OPENAT, LINUX_AT_FDCWD, (long)"/proc", LINUX_O_RDONLY | LINUX_O_DIRECTORY, 0);
    if (fd < 0) {
        return -1;
    }

    for (;;) {
        long bytes = linux_syscall3(LINUX_SYS_GETDENTS64, fd, (long)buffer, sizeof(buffer));
        unsigned long offset = 0;

        if (bytes == 0) {
            break;
        }

        if (bytes < 0) {
            linux_syscall1(LINUX_SYS_CLOSE, fd);
            return -1;
        }

        while (offset < (unsigned long)bytes && count < entry_capacity) {
            struct linux_dirent64 *entry = (struct linux_dirent64 *)(buffer + offset);
            const char *name = entry->d_name;

            if (linux_is_digit_string(name)) {
                char proc_dir[1024];
                char status_path[1024];

                entries_out[count].pid = linux_parse_pid_value(name);
                entries_out[count].ppid = 0;
                entries_out[count].uid = 0;
                entries_out[count].rss_kb = 0;
                linux_copy_string(entries_out[count].state, sizeof(entries_out[count].state), "?");
                linux_copy_string(entries_out[count].user, sizeof(entries_out[count].user), "?");
                linux_copy_string(entries_out[count].name, sizeof(entries_out[count].name), name);

                if (linux_join_path("/proc", name, proc_dir, sizeof(proc_dir)) == 0 &&
                    linux_join_path(proc_dir, "status", status_path, sizeof(status_path)) == 0) {
                    linux_load_process_status(status_path, &entries_out[count]);
                }

                count += 1;
            }

            offset += entry->d_reclen;
        }
    }

    linux_syscall1(LINUX_SYS_CLOSE, fd);
    *count_out = count;
    return 0;
}
