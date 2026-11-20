// 并发 B 期切片（有界通道 + join_until）的验收测试。
//
// 分两层：
//   * 原语层：直接调 `runtime/channel.cpp` / `runtime/task.cpp` 的五个入口，
//     钉住「缓冲、关闭、取消、两种 join_until 结局」的语义。任务在测试进程里
//     真的起线程，所以每一条都自己设上限，不靠 ctest 的全局超时兜底。
//   * 端到端层：编译并运行 `examples/channels.ths`。例子里只有一个生产者与一个
//     消费者，答案（0+1+2+3=6）与线程交错无关 —— 这就是「例子是规格」的前提。
//
// 已知边界（写在 specs/verifications/CONCURRENCY-B.md）：
//   * 看不见取消位的任务（纯计算、能力调用）不会被 join_until 打断；
//   * 假时钟不前进，所以「到点」这条路由「截止时刻 <= 现在」直接触发，
//     而不是靠真等一段时间。
//
// 不碰 M:N 调度器：这里所有任务仍然是一个任务一个线程（6.1 A 期）。

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "../runtime/channel.h"
#include "../runtime/clock.h"
#include "../runtime/memory.h"
#include "../runtime/task.h"
#include "thesis/toolchain.h"

namespace {

using thesis::captureProcess;
using thesis::ProcResult;

int failures = 0;
void check(bool condition, const std::string &what) {
  if (condition) {
    std::printf("  ok   %s\n", what.c_str());
  } else {
    ++failures;
    std::printf("  FAIL %s\n", what.c_str());
  }
}

std::string normalize(std::string text) {
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
      out.push_back('\n');
      ++i;
      continue;
    }
    out.push_back(text[i]);
  }
  return out;
}

struct Run {
  std::string stdoutText;
  std::string stderrText;
  int code = -1;
};

std::string g_exe;

Run run(const std::vector<std::string> &arguments) {
  ProcResult result = captureProcess(g_exe, arguments);
  Run out;
  out.stdoutText = normalize(result.stdoutText);
  out.stderrText = normalize(result.stderrText);
  out.code = result.code;
  return out;
}

bool contains(const std::string &hay, const std::string &needle) {
  return hay.find(needle) != std::string::npos;
}

/* ---------- 任务入口 ---------- */

struct RecvContext {
  void *channel = nullptr;
};

/// 阻塞在 recv 上的任务：收到值就写进结果槽，被取消 / 关闭就写 -1。
void recvEntry(void *raw, void *result) noexcept {
  auto *context = static_cast<RecvContext *>(raw);
  int64_t value = 0;
  *static_cast<int64_t *>(result) =
      thesis_channel_recv(context->channel, &value) ? value : -1;
}

struct SlowContext {
  int64_t millis = 0;
  int64_t value = 0;
};

/// 睡一会儿再写结果的纯任务：给 join_until 的「按时完成」那条路用。
void slowEntry(void *raw, void *result) noexcept {
  auto *context = static_cast<SlowContext *>(raw);
  std::this_thread::sleep_for(std::chrono::milliseconds(context->millis));
  *static_cast<int64_t *>(result) = context->value;
}

int64_t elapsedMillis(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
      .count();
}

/* ---------- ① 有界缓冲：先放后取 ---------- */

void buffered_roundtrip() {
  void *channel = thesis_channel_new(2, sizeof(int64_t), nullptr);
  int64_t first = 7;
  int64_t second = 8;
  check(thesis_channel_send(channel, &first) == 1, "send 进空通道");
  check(thesis_channel_send(channel, &second) == 1, "send 进还有空位的通道");
  int64_t out = 0;
  check(thesis_channel_recv(channel, &out) == 1 && out == 7, "recv 按先进先出拿到 7");
  check(thesis_channel_recv(channel, &out) == 1 && out == 8, "recv 拿到 8");
  thesis_channel_close(channel);
  check(thesis_channel_recv(channel, &out) == 0, "关闭且取空之后 recv -> None");
  check(thesis_channel_send(channel, &first) == 0, "关闭之后 send -> false");
  thesis_channel_destroy(channel);
  check(thesis_live_channels() == 0, "通道句柄计数回到 0");
}

/* ---------- ② 空了就等：另一个线程送进去 ---------- */

void blocked_recv_waits_for_send() {
  void *channel = thesis_channel_new(1, sizeof(int64_t), nullptr);
  auto *context = static_cast<RecvContext *>(thesis_task_context_new(sizeof(RecvContext)));
  context->channel = channel;
  void *task = thesis_spawn(recvEntry, context, sizeof(int64_t), nullptr);
  // 让工作线程先真的阻塞在 recv 上；即使它还没跑到，send 之后也会读到。
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  int64_t value = 42;
  check(thesis_channel_send(channel, &value) == 1, "主线程 send 叫醒等待者");
  const auto start = std::chrono::steady_clock::now();
  int64_t *result = static_cast<int64_t *>(thesis_join(task));
  check(*result == 42, "阻塞的 recv 拿到了送进来的值");
  check(elapsedMillis(start) < 2000, "join 没有卡住（< 2s）");
  thesis_task_destroy(task);
  thesis_channel_destroy(channel);
  check(thesis_live_tasks() == 0 && thesis_live_channels() == 0,
        "任务与通道句柄计数都回到 0");
}

/* ---------- ③ 取消：阻塞在 recv 上的任务收到取消 ---------- */

void cancel_wakes_blocked_recv() {
  void *channel = thesis_channel_new(1, sizeof(int64_t), nullptr);
  auto *context = static_cast<RecvContext *>(thesis_task_context_new(sizeof(RecvContext)));
  context->channel = channel;
  void *task = thesis_spawn(recvEntry, context, sizeof(int64_t), nullptr);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  thesis_task_cancel(task);
  const auto start = std::chrono::steady_clock::now();
  int64_t *result = static_cast<int64_t *>(thesis_join(task));
  check(*result == -1, "被取消的 recv 返回 None");
  check(elapsedMillis(start) < 2000, "取消之后 2s 内收尾（轮询 2ms）");
  thesis_task_destroy(task);
  thesis_channel_destroy(channel);
}

/* ---------- ④ join_until：按时完成 ---------- */

void join_until_returns_some() {
  auto *context = static_cast<SlowContext *>(thesis_task_context_new(sizeof(SlowContext)));
  context->millis = 20;
  context->value = 99;
  void *task = thesis_spawn(slowEntry, context, sizeof(int64_t), nullptr);
  const int64_t deadline = thesis_clock_now_millis(nullptr) + 5000;
  check(thesis_join_until(task, nullptr, deadline) == 1, "真时钟 + 5s 截止：任务按时结束 -> Some");
  check(*static_cast<int64_t *>(thesis_join(task)) == 99, "Some 里的值是任务写的 99");
  thesis_task_destroy(task);
  check(thesis_live_tasks() == 0, "join_until 结束之后任务计数回到 0");
}

/* ---------- ⑤ join_until：到点 ---------- */

void join_until_returns_none_on_deadline() {
  void *channel = thesis_channel_new(1, sizeof(int64_t), nullptr);
  auto *context = static_cast<RecvContext *>(thesis_task_context_new(sizeof(RecvContext)));
  context->channel = channel;
  void *task = thesis_spawn(recvEntry, context, sizeof(int64_t), nullptr);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  // 假时钟起点 0：now_millis = 0，截止写 0 就是「已经到点」。不需要真睡。
  void *clock = thesis_fake_clock_new(0);
  const auto start = std::chrono::steady_clock::now();
  const int64_t status = thesis_join_until(task, clock, 0);
  check(status == 0, "截止时刻 <= 现在：join_until -> None");
  check(elapsedMillis(start) < 2000, "到点路径先取消再等收尾，2s 内返回");
  check(*static_cast<int64_t *>(thesis_join(task)) == -1, "被取消的 recv 收尾成了 None");
  thesis_task_destroy(task);
  thesis_channel_destroy(channel);
}

/* ---------- ⑥ 端到端：examples/channels.ths ---------- */

void example_channels_is_deterministic() {
  Run executed = run({"run", "../examples/channels.ths"});
  if (executed.code != 0) {
    std::printf("  stderr:\n%s\n", executed.stderrText.c_str());
    check(false, "thesis run examples/channels.ths 正常退出");
    return;
  }
  // 缺少 example 的函数会先打一行 warning 到 stdout（`feed` / `consume` /
  // `main` 拿不到合成探针），所以只钉最后一行。
  std::string tail = executed.stdoutText;
  while (!tail.empty() && (tail.back() == '\n' || tail.back() == ' ')) tail.pop_back();
  const size_t breakAt = tail.rfind('\n');
  if (breakAt != std::string::npos) tail = tail.substr(breakAt + 1);
  check(tail == "6", "通道例子输出 6（0+1+2+3，与线程交错无关）");
  Run tested = run({"test", "--leak-check", "../examples/channels.ths"});
  if (tested.code != 0) {
    std::printf("  stderr:\n%s\n", tested.stderrText.c_str());
    check(false, "thesis test --leak-check examples/channels.ths 正常退出");
    return;
  }
  check(contains(tested.stdoutText, "0 个不平衡"),
        "通道例子的逐例内存检查没有不平衡");
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: concurrency_tests <thesis.exe>\n");
    return 2;
  }
  g_exe = argv[1];
  std::printf("concurrency:\n");
  buffered_roundtrip();
  blocked_recv_waits_for_send();
  cancel_wakes_blocked_recv();
  join_until_returns_some();
  join_until_returns_none_on_deadline();
  example_channels_is_deterministic();
  check(thesis_live_objects() == 0, "原生原语层没有留下托管对象");
  if (failures != 0) {
    std::printf("concurrency: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("concurrency: all checks passed\n");
  return 0;
}
