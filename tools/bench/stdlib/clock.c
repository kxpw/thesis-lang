/* Single-threaded monotonic clock for the stdlib benchmark only. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

static int64_t elapsed[64];
#ifdef _WIN32
static int64_t frequency;
#endif

int64_t sb_tick(void) {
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

void sb_reset(void) {
#ifdef _WIN32
    LARGE_INTEGER rate;
    QueryPerformanceFrequency(&rate);
    frequency = rate.QuadPart;
#endif
    for (int i = 0; i < 64; ++i) elapsed[i] = 0;
}

/* Accumulate the interval that started at `start` into its stage slot. */
void sb_finish(int64_t start, int64_t stage) {
    int64_t delta = sb_tick() - start;
    if (stage < 0 || stage >= 64) return;
#ifdef _WIN32
    delta = (int64_t)((double)delta * (1e9 / (double)frequency));
#endif
    elapsed[stage] += delta;
}

int64_t sb_read(int64_t stage) {
    return (stage >= 0 && stage < 64) ? elapsed[stage] : -1;
}
