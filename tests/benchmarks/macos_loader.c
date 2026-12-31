/* Hosted measurement parent only. The two child images use the same counter. */
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef unsigned long long Tick;

static Tick now(void) {
    Tick t;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0\n\tisb" : "=r"(t) :: "memory");
    return t;
}

static int check(int rc, const char *operation) {
    if (rc) fprintf(stderr, "%s: %s\n", operation, strerror(rc));
    return rc;
}

/* The SDK recorded in each Mach-O can select different virtual counter rates. */
static Tick ns(Tick ticks, Tick hz) {
    return (ticks / hz) * 1000000000ULL + (ticks % hz) * 1000000000ULL / hz;
}

int main(int argc, char **argv) {
    if (argc != 6) {
        fputs("usage: loader IMAGE_ID KIND PHASE PROGRAM SERIAL\n", stderr);
        return 2;
    }
    char *endptr;
    Tick serial = strtoull(argv[5], &endptr, 10);
    if (!serial || *endptr) { fputs("loader: invalid serial\n", stderr); return 2; }
    Tick frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    if (!frequency) { fputs("loader: missing parent counter frequency\n", stderr); return 1; }
    char *args[] = {argv[4], NULL};
    char *env[] = {"LC_ALL=C", "PATH=/bin:/usr/bin", NULL};
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    int fds[2];
    if (pipe(fds)) { perror("pipe"); return 1; }
    if (fcntl(fds[0], F_SETFL, O_NONBLOCK) < 0) { perror("fcntl"); return 1; }
    if (check(posix_spawn_file_actions_init(&actions), "actions") ||
        check(posix_spawn_file_actions_adddup2(&actions, fds[1], 1), "dup2") ||
        check(posix_spawnattr_init(&attr), "attributes")) return 1;

    for (int i = 0; i <= 10; ++i) {
        int suspended = i % 2;
        short flags = POSIX_SPAWN_CLOEXEC_DEFAULT | (suspended ? POSIX_SPAWN_START_SUSPENDED : 0);
        if (check(posix_spawnattr_setflags(&attr, flags), "flags")) return 1;
        pid_t pid;
        Tick start = now();
        int rc = posix_spawn(&pid, args[0], &actions, &attr, args, env);
        Tick spawned = now();
        if (check(rc, "posix_spawn")) return 1;
        Tick resume = now();
        if (suspended && kill(pid, SIGCONT)) { perror("SIGCONT"); return 1; }
        int status;
        if (waitpid(pid, &status, 0) != pid) { perror("waitpid"); return 1; }
        Tick end = now(), child[4];
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
            read(fds[0], child, sizeof(child)) != sizeof(child) || !child[2] || child[3] != serial) {
            fputs("loader: invalid child status, serial or markers\n", stderr);
            return 1;
        }
        start = ns(start, frequency);
        spawned = ns(spawned, frequency);
        resume = ns(resume, frequency);
        end = ns(end, frequency);
        child[0] = ns(child[0], child[2]);
        child[1] = ns(child[1], child[2]);
        if (child[1] < (suspended ? resume : start) || child[1] > end ||
            (child[0] && (child[0] < (suspended ? resume : start) || child[0] > child[1]))) {
            fputs("loader: inconsistent parent/child timestamps\n", stderr);
            return 1;
        }
        if (printf("%s,%s,%s,%d,%d,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                   argv[1], argv[2], argv[3], i, suspended, frequency, child[2], start, spawned,
                   suspended ? resume : 0, child[0], child[1], end) < 0) return 1;
    }
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    close(fds[0]);
    close(fds[1]);
    return fflush(stdout) != 0;
}
