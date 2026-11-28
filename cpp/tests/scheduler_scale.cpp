// 同一批 CPU 任务在不同 worker 数量下跑，报告吞吐而不把机器速度当成 CI 门槛。
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "../runtime/sched.h"
#include "../runtime/task.h"

namespace {
constexpr int jobs = 256;
constexpr uint64_t repetitions = 800000;

uint64_t compute(uint64_t seed) noexcept {
  for (uint64_t n = 0; n < repetitions; ++n)
    seed = (seed ^ (seed >> 29)) * UINT64_C(0x9e3779b97f4a7c15) + n;
  return seed;
}

void work(void *context, void *result) {
  *static_cast<uint64_t *>(result) = compute(*static_cast<uint64_t *>(context));
}
}

int main(int argc, char **argv) {
  if (thesis::sched::threadBackend()) {
    std::printf("thread backend: M:N scheduler scale test skipped\n");
    return 0;
  }
  if (argc != 2) return 2;
  char *end = nullptr;
  const long workers = std::strtol(argv[1], &end, 10);
  if (*end != '\0' || workers < 1 || workers > 16) return 2;
#ifdef _WIN32
  _putenv_s("THESIS_WORKERS", argv[1]);
  _putenv_s("THESIS_SCHED", "mn");
#else
  setenv("THESIS_WORKERS", argv[1], 1);
  setenv("THESIS_SCHED", "mn", 1);
#endif

  std::vector<uint64_t> expected;
  for (int i = 0; i < jobs; ++i) expected.push_back(compute(i + 1));
  std::vector<void *> handles;
  handles.reserve(jobs);
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < jobs; ++i) {
    auto *seed = static_cast<uint64_t *>(thesis_task_context_new(sizeof(uint64_t)));
    *seed = i + 1;
    handles.push_back(thesis_spawn(work, seed, sizeof(uint64_t), nullptr));
  }
  int errors = 0;
  uint64_t checksum = 0;
  for (int i = 0; i < jobs; ++i) {
    const uint64_t result = *static_cast<const uint64_t *>(thesis_join(handles[i]));
    if (result != expected[i]) ++errors;
    checksum ^= result;
    thesis_task_destroy(handles[i]);
  }
  const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::printf("workers=%lld jobs=%d time=%.3f ms throughput=%.2f jobs/s checksum=%llu failures=%d\n",
              static_cast<long long>(thesis_sched_workers()), jobs, elapsed * 1000.0, jobs / elapsed,
              static_cast<unsigned long long>(checksum), errors);
  return errors || thesis_sched_workers() != workers || thesis_live_tasks() != 0 ? 1 : 0;
}
