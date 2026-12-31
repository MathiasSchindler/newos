#include "../../src/arch/aarch64/macos/syscall.h"

typedef unsigned long long Tick;
static const volatile char image_id[] = PROBE_ID;
static Tick stamps[4];

static inline Tick now(void) {
    Tick t;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0\n\tisb" : "=r"(t) :: "memory");
    return t;
}

#ifdef NEWOS_MACOS_NEWLINKER
void entry(void) __asm__("__start");
void entry(void) {
#else
__attribute__((constructor)) static void before_main(void) {
    stamps[0] = now();
}

int main(void) {
#endif
    stamps[1] = now();
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(stamps[2]));
    stamps[3] = PROBE_SERIAL;
    long written = darwin_raw_syscall3(DARWIN_SYS_WRITE, 1, (long)stamps, sizeof(stamps));
    int status = written != sizeof(stamps) || !image_id[0];
#ifdef NEWOS_MACOS_NEWLINKER
    darwin_raw_syscall1(DARWIN_SYS_EXIT, status);
#else
    return status;
#endif
}
