/* Bench-only, single-threaded, monotonic timers. No logging on the hot path. */
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

enum { EMPTY_INTERVAL = 18, STAGE_COUNT = EMPTY_INTERVAL + 1 };
static int64_t total[STAGE_COUNT], count[STAGE_COUNT];
#ifdef _WIN32
static int64_t frequency;
#endif

int64_t json_stage_tick(void) {
#ifdef _WIN32
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
#endif
}

void json_stage_stop(int64_t start, int64_t stage) {
    int64_t end = json_stage_tick();
    total[stage] += end - start;
    count[stage]++;
}

void json_stage_reset(int64_t calibration_samples) {
#ifdef _WIN32
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    frequency = f.QuadPart;
#endif
    for (int i = 0; i < STAGE_COUNT; ++i) total[i] = count[i] = 0;
    for (int64_t i = 0; i < calibration_samples; ++i) {
        int64_t start = json_stage_tick();
        json_stage_stop(start, EMPTY_INTERVAL);
    }
}

int64_t json_stage_read(int64_t stage, int64_t counts) {
    if (counts) return count[stage];
#ifdef _WIN32
    return (int64_t)((double)total[stage] * 1e9 / (double)frequency);
#else
    return total[stage];
#endif
}
