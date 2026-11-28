/* Single-threaded monotonic clock for the map benchmark only. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

static int64_t elapsed[32];
#ifdef _WIN32
static int64_t frequency;
#endif

int64_t map_bench_tick(void) {
#ifdef _WIN32
    LARGE_INTEGER stamp;
    QueryPerformanceCounter(&stamp);
    return stamp.QuadPart;
#else
    struct timespec stamp;
    clock_gettime(CLOCK_MONOTONIC, &stamp);
    return (int64_t)stamp.tv_sec * 1000000000 + stamp.tv_nsec;
#endif
}

void map_bench_reset(void) {
#ifdef _WIN32
    LARGE_INTEGER rate;
    QueryPerformanceFrequency(&rate);
    frequency = rate.QuadPart;
#endif
    for (int i = 0; i < 32; ++i) elapsed[i] = 0;
}

void map_bench_stop(int64_t start, int64_t stage) {
    elapsed[stage] += map_bench_tick() - start;
}

int64_t map_bench_read(int64_t stage) {
#ifdef _WIN32
    return (int64_t)(elapsed[stage] * (1e9 / frequency));
#else
    return elapsed[stage];
#endif
}
