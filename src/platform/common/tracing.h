#ifndef NEWOS_PLATFORM_COMMON_TRACING_H
#define NEWOS_PLATFORM_COMMON_TRACING_H

#include "platform.h"
#include "runtime.h"

static const char *platform_trace_name(long number) {
#if defined(__APPLE__)
    switch (number) {
        case 1: return "exit";
        case 2: return "fork";
        case 3: return "read";
        case 4: return "write";
        case 5: return "open";
        case 6: return "close";
        case 7: return "wait4";
        case 9: return "link";
        case 10: return "unlink";
        case 12: return "chdir";
        case 14: return "mknod";
        case 15: return "chmod";
        case 16: return "chown";
        case 20: return "getpid";
        case 24: return "getuid";
        case 26: return "ptrace";
        case 29: return "recvfrom";
        case 30: return "accept";
        case 33: return "access";
        case 36: return "sync";
        case 37: return "kill";
        case 42: return "pipe";
        case 47: return "getgid";
        case 54: return "ioctl";
        case 57: return "symlink";
        case 58: return "readlink";
        case 59: return "execve";
        case 73: return "munmap";
        case 79: return "getgroups";
        case 90: return "dup2";
        case 92: return "fcntl";
        case 93: return "select";
        case 95: return "fsync";
        case 97: return "socket";
        case 98: return "connect";
        case 104: return "bind";
        case 105: return "setsockopt";
        case 106: return "listen";
        case 116: return "gettimeofday";
        case 118: return "getsockopt";
        case 128: return "rename";
        case 132: return "mkfifo";
        case 133: return "sendto";
        case 134: return "shutdown";
        case 136: return "mkdir";
        case 137: return "rmdir";
        case 138: return "utimes";
        case 157: return "statfs";
        case 159: return "unmount";
        case 197: return "mmap";
        case 199: return "lseek";
        case 201: return "ftruncate";
        case 202: return "sysctl";
        case 230: return "poll";
        case 274: return "sysctlbyname";
        case 336: return "proc_info";
        case 338: return "stat64";
        case 339: return "fstat64";
        case 340: return "lstat64";
        case 344: return "getdirentries64";
        case 345: return "statfs64";
        case 364: return "lchown";
        case 500: return "getentropy";
        default: return "syscall";
    }
#elif defined(_WIN32)
    switch (number) {
        case 0: return "read";
        case 1: return "write";
        case 2: return "open";
        case 3: return "close";
        default: return "call";
    }
#else
    switch (number) {
        case 0: return "read";
        case 1: return "write";
        case 2: return "open";
        case 3: return "close";
        case 4: return "stat";
        case 5: return "fstat";
        case 6: return "lstat";
        case 7: return "poll";
        case 8: return "lseek";
        case 9: return "mmap";
        case 10: return "mprotect";
        case 11: return "munmap";
        case 12: return "brk";
        case 13: return "rt_sigaction";
        case 14: return "rt_sigprocmask";
        case 16: return "ioctl";
        case 17: return "pread64";
        case 18: return "pwrite64";
        case 20: return "writev";
        case 21: return "access";
        case 23: return "select";
        case 24: return "sched_yield";
        case 25: return "mremap";
        case 26: return "msync";
        case 28: return "madvise";
        case 32: return "dup";
        case 33: return "dup2";
        case 35: return "nanosleep";
        case 38: return "setitimer";
        case 39: return "getpid";
        case 41: return "socket";
        case 42: return "connect";
        case 43: return "accept";
        case 44: return "sendto";
        case 45: return "recvfrom";
        case 46: return "sendmsg";
        case 47: return "recvmsg";
        case 48: return "shutdown";
        case 49: return "bind";
        case 50: return "listen";
        case 51: return "getsockname";
        case 52: return "getpeername";
        case 53: return "socketpair";
        case 54: return "setsockopt";
        case 55: return "getsockopt";
        case 56: return "clone";
        case 57: return "fork";
        case 58: return "vfork";
        case 59: return "execve";
        case 60: return "exit";
        case 61: return "wait4";
        case 62: return "kill";
        case 63: return "uname";
        case 72: return "fcntl";
        case 73: return "flock";
        case 74: return "fsync";
        case 75: return "fdatasync";
        case 76: return "truncate";
        case 77: return "ftruncate";
        case 78: return "getdents";
        case 79: return "getcwd";
        case 80: return "chdir";
        case 81: return "fchdir";
        case 82: return "rename";
        case 83: return "mkdir";
        case 84: return "rmdir";
        case 85: return "creat";
        case 86: return "link";
        case 87: return "unlink";
        case 88: return "symlink";
        case 89: return "readlink";
        case 90: return "chmod";
        case 91: return "fchmod";
        case 97: return "getrlimit";
        case 101: return "ptrace";
        case 102: return "getuid";
        case 103: return "syslog";
        case 104: return "getgid";
        case 105: return "setuid";
        case 106: return "setgid";
        case 107: return "geteuid";
        case 108: return "getegid";
        case 110: return "getppid";
        case 111: return "getpgrp";
        case 112: return "setsid";
        case 113: return "setreuid";
        case 114: return "setregid";
        case 116: return "setgroups";
        case 118: return "setresuid";
        case 119: return "getresuid";
        case 131: return "sigaltstack";
        case 137: return "statfs";
        case 138: return "fstatfs";
        case 157: return "prctl";
        case 158: return "arch_prctl";
        case 162: return "sync";
        case 165: return "mount";
        case 166: return "umount2";
        case 169: return "reboot";
        case 170: return "sethostname";
        case 186: return "gettid";
        case 202: return "futex";
        case 204: return "sched_getaffinity";
        case 217: return "getdents64";
        case 228: return "clock_gettime";
        case 231: return "exit_group";
        case 232: return "epoll_wait";
        case 233: return "epoll_ctl";
        case 257: return "openat";
        case 258: return "mkdirat";
        case 259: return "mknodat";
        case 260: return "fchownat";
        case 261: return "futimesat";
        case 262: return "newfstatat";
        case 263: return "unlinkat";
        case 264: return "renameat";
        case 265: return "linkat";
        case 266: return "symlinkat";
        case 267: return "readlinkat";
        case 268: return "fchmodat";
        case 270: return "pselect6";
        case 271: return "ppoll";
        case 273: return "set_robust_list";
        case 280: return "utimensat";
        case 288: return "accept4";
        case 291: return "epoll_create1";
        case 292: return "dup3";
        case 293: return "pipe2";
        case 302: return "prlimit64";
        case 318: return "getrandom";
        case 332: return "statx";
        case 334: return "rseq";
        case 436: return "close_range";
        default: return "syscall";
    }
#endif
}

static const char *platform_trace_errno(long result) {
#if defined(_WIN32)
    (void)result;
    return 0;
#else
    long error = result < 0 ? -result : result;
    switch (error) {
        case 1: return "EPERM";
        case 2: return "ENOENT";
        case 3: return "ESRCH";
        case 4: return "EINTR";
        case 5: return "EIO";
        case 6: return "ENXIO";
        case 9: return "EBADF";
        case 10: return "ECHILD";
        case 11: return "EAGAIN";
        case 12: return "ENOMEM";
        case 13: return "EACCES";
        case 14: return "EFAULT";
        case 16: return "EBUSY";
        case 17: return "EEXIST";
        case 18: return "EXDEV";
        case 19: return "ENODEV";
        case 20: return "ENOTDIR";
        case 21: return "EISDIR";
        case 22: return "EINVAL";
        case 23: return "ENFILE";
        case 24: return "EMFILE";
        case 25: return "ENOTTY";
        case 27: return "EFBIG";
        case 28: return "ENOSPC";
        case 29: return "ESPIPE";
        case 30: return "EROFS";
        case 31: return "EMLINK";
        case 32: return "EPIPE";
        case 34: return "ERANGE";
        case 36: return "ENAMETOOLONG";
        case 38: return "ENOSYS";
        case 39: return "ENOTEMPTY";
        case 40: return "ELOOP";
        case 60: return "ETIMEDOUT";
        case 61: return "ECONNREFUSED";
        default: return 0;
    }
#endif
}

typedef struct {
    unsigned long mask;
    char name[16];
} PlatformTraceFlag;

static const PlatformTraceFlag platform_trace_flags[] = {
    {0x1, "O_WRONLY"}, {0x2, "O_RDWR"},
#if defined(__APPLE__)
    {0x8, "O_APPEND"}, {0x100, "O_NOFOLLOW"}, {0x200, "O_CREAT"},
    {0x400, "O_TRUNC"}, {0x800, "O_EXCL"}, {0x100000, "O_DIRECTORY"}
#else
    {0x40, "O_CREAT"}, {0x80, "O_EXCL"}, {0x200, "O_TRUNC"},
    {0x400, "O_APPEND"}, {0x10000, "O_DIRECTORY"}
#endif
};

static int platform_trace_open_flags(long number, int arg) {
#if defined(__APPLE__)
    return number == 5 && arg == 1;
#else
    return (number == 2 && arg == 1) || (number == 257 && arg == 2);
#endif
}

static int platform_trace_is_write(long number) {
#if defined(_WIN32)
    (void)number;
    return 0;
#elif defined(__APPLE__)
    return number == 4;
#else
    return number == 1;
#endif
}

static int platform_trace_counts_bytes(long number) {
#if defined(__APPLE__)
    return number == 3 || number == 4;
#else
    return number == 0 || number == 1 || number == 17 || number == 18;
#endif
}


#if defined(__APPLE__)
#include "../macos/trace_replay.h"
#else
static int platform_trace_replay(const char *path, PlatformSyscallTraceCallback callback, void *context) {
    (void)path;
    (void)callback;
    (void)context;
    return 1;
}
#endif

#endif
