#ifndef RUNTIME_BENCH_H
#define RUNTIME_BENCH_H

#include <stddef.h>
#include <stdint.h>

typedef unsigned long long Result;
typedef Result (*Operation)(size_t);

int measure(const char *name, size_t size, size_t bytes, Operation op, Result expected);
int bench_error(const char *where, int line);
int runtime_workloads(void);

#define CHECK(test) do { if (!(test)) return bench_error(__func__, __LINE__); } while (0)
#define RUN(name, size, bytes, op, expected) \
    do { if (measure(name, size, bytes, op, expected)) return 1; } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

#endif
