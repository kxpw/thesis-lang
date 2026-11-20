#include "../runtime/net.h"
#include "../runtime/bytes.h"
#include "../runtime/memory.h"
#include "../runtime/poller.h"
#include "../runtime/task.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {
int failures = 0;
void check(bool passed, const char *name) {
  if (!passed) { std::fprintf(stderr, "FAIL %s\n", name); ++failures; }
}
void *text(const char *value) { return thesis_text_from_utf8(value, 9); }

bool waitForIo() {
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (thesis_io_waiters() == 0 && std::chrono::steady_clock::now() < until)
    std::this_thread::yield();
  return thesis_io_waiters() != 0;
}

void churn() {
  const auto baseline = thesis_net_live_handles();
  void *host = text("127.0.0.1");
  int64_t error = -1;
  void *listener = thesis_net_listen_raw(nullptr, host, 0, &error);
  check(listener != nullptr && error == -1, "listen loopback");
  if (!listener) { thesis_release(host); return; }
  const auto port = thesis_net_local_port_raw(nullptr, listener, &error);
  void *stale = nullptr;
  for (int i = 0; i < 300; ++i) {
    void *client = thesis_net_connect_raw(nullptr, host, port, &error);
    check(client != nullptr && error == -1, "connect churn");
    if (!client) break;
    void *server = thesis_net_accept_raw(nullptr, listener, &error);
    check(server != nullptr && error == -1, "accept churn");
    if (!server) { thesis_net_close_raw(nullptr, client); break; }
    thesis_net_close_raw(nullptr, server);
    thesis_net_close_raw(nullptr, client);
    stale = client;
    check(thesis_net_live_handles() == baseline + 1, "churn registry returns to listener baseline");
  }
  void *replacement = thesis_fake_net_listener(123);
  check(replacement != stale, "closed identities are never recycled");
  void *invalid = thesis_net_recv_raw(nullptr, stale, 1, &error);
  check(invalid == nullptr && error == 7, "stale token is rejected after new allocation");
  thesis_net_close_raw(nullptr, replacement);
  thesis_net_close_raw(nullptr, listener);
  thesis_net_close_raw(nullptr, listener);
  check(thesis_net_live_handles() == baseline, "all handles released and double close is harmless");
  check(thesis_net_live_storage() == baseline, "churn releases control block storage");
  thesis_release(host);
}

void closeReceiving() {
  const auto baseline = thesis_net_live_handles();
  void *host = text("127.0.0.1");
  int64_t error = -1;
  void *listener = thesis_net_listen_raw(nullptr, host, 0, &error);
  check(listener != nullptr, "listen for close race");
  if (!listener) { thesis_release(host); return; }
  const auto port = thesis_net_local_port_raw(nullptr, listener, &error);
  void *client = thesis_net_connect_raw(nullptr, host, port, &error);
  void *server = client ? thesis_net_accept_raw(nullptr, listener, &error) : nullptr;
  check(client && server, "close race endpoints");
  if (server) {
    thesis_net_set_recv_timeout_ms(server, 3000);
    std::atomic<bool> completed{false};
    std::thread receiver([&] {
      int64_t local = -1;
      void *result = thesis_net_recv_raw(nullptr, server, 64, &local);
      if (result) thesis_release(result);
      completed.store(result == nullptr && local == 7, std::memory_order_release);
    });
    check(waitForIo(), "receive registered before close");
    thesis_net_close_raw(nullptr, server);
    receiver.join();
    check(completed.load(std::memory_order_acquire), "close wakes receive with invalid handle");
  }
  thesis_net_close_raw(nullptr, client);
  thesis_net_close_raw(nullptr, listener);
  thesis_release(host);
  check(thesis_net_live_handles() == baseline, "close race returns registry to baseline");
  check(thesis_net_live_storage() == baseline, "closed receive lease releases control block storage");
}

void deadlines() {
  const auto baseline = thesis_net_live_handles();
  void *host = text("127.0.0.1");
  int64_t error = -1;
  check(thesis_net_connect_timeout_raw(nullptr, host, 1, 0, &error) == nullptr && error == 1,
        "nonpositive connect budget fails immediately");
  void *listener = thesis_net_listen_raw(nullptr, host, 0, &error);
  check(listener != nullptr, "listen for deadline test");
  if (!listener) { thesis_release(host); return; }
  void *client = thesis_net_connect_timeout_raw(nullptr, host, thesis_net_local_port_raw(nullptr, listener, &error), 2000, &error);
  void *server = client ? thesis_net_accept_raw(nullptr, listener, &error) : nullptr;
  check(client && server, "deadline endpoints");
  if (server) {
    thesis_net_set_deadline_ms(server, 40);
    const auto start = std::chrono::steady_clock::now();
    void *bytes = thesis_net_recv_raw(nullptr, server, 32, &error);
    if (bytes) thesis_release(bytes);
    check(bytes == nullptr && error == 5, "deadline interrupts receive");
    check(std::chrono::steady_clock::now() - start < std::chrono::seconds(1), "deadline is bounded");
    const auto retry = std::chrono::steady_clock::now();
    bytes = thesis_net_recv_raw(nullptr, server, 32, &error);
    if (bytes) thesis_release(bytes);
    check(bytes == nullptr && error == 5, "expired deadline remains expired on retry");
    check(std::chrono::steady_clock::now() - retry < std::chrono::milliseconds(100), "retry does not reset deadline budget");
  }
  thesis_net_close_raw(nullptr, server);
  thesis_net_close_raw(nullptr, client);
  thesis_net_close_raw(nullptr, listener);
  thesis_release(host);
  check(thesis_net_live_handles() == baseline && thesis_net_live_storage() == baseline, "deadline test releases all resource storage");
}

void receiveTask(void *context, void *result) {
  void *handle = *static_cast<void **>(context);
  const auto *token = thesis_task_cancel_token();
  if (!token) { *static_cast<int64_t *>(result) = 0; return; }
  std::atomic<bool> finished{false}, observed{false};
  std::thread observer([&] {
    while (!finished.load(std::memory_order_acquire) && !token->load(std::memory_order_acquire))
      std::this_thread::yield();
    observed.store(token->load(std::memory_order_acquire), std::memory_order_release);
  });
  int64_t error = -1;
  void *bytes = thesis_net_recv_raw(nullptr, handle, 64, &error);
  if (bytes) thesis_release(bytes);
  finished.store(true, std::memory_order_release);
  observer.join(); // the token is not allowed to outlive this entry
  *static_cast<int64_t *>(result) = bytes == nullptr && error == 9 && observed.load() ? 1 : 0;
}
void computeTask(void *, void *result) {
  *static_cast<int64_t *>(result) = thesis_task_cancel_token() ? 42 : -1;
}

void cancellationAndParking() {
  const auto baseline = thesis_net_live_handles();
  void *host = text("127.0.0.1");
  int64_t error = -1;
  void *listener = thesis_net_listen_raw(nullptr, host, 0, &error);
  check(listener != nullptr, "listen for task test");
  if (!listener) { thesis_release(host); return; }
  void *client = thesis_net_connect_raw(nullptr, host, thesis_net_local_port_raw(nullptr, listener, &error), &error);
  void *server = client ? thesis_net_accept_raw(nullptr, listener, &error) : nullptr;
  if (server) {
    thesis_net_set_recv_timeout_ms(server, 3000);
    auto *context = static_cast<void **>(thesis_task_context_new(sizeof(void *)));
    *context = server;
    void *receiving = thesis_spawn(receiveTask, context, sizeof(int64_t), nullptr);
    check(waitForIo(), "task receive is suspended in poller");
    const auto computeStart = std::chrono::steady_clock::now();
    void *computing = thesis_spawn(computeTask, thesis_task_context_new(1), sizeof(int64_t), nullptr);
    check(*static_cast<int64_t *>(thesis_join(computing)) == 42, "another task computes while receive is suspended");
    check(std::chrono::steady_clock::now() - computeStart < std::chrono::seconds(1), "single worker is not occupied by parked receive");
    thesis_task_cancel(receiving);
    const auto cancelled = *static_cast<int64_t *>(thesis_join(receiving));
    check(cancelled == 1, "task cancellation wakes socket wait");
    thesis_task_destroy(computing);
    thesis_task_destroy(receiving);
  }
  thesis_net_close_raw(nullptr, server);
  thesis_net_close_raw(nullptr, client);
  thesis_net_close_raw(nullptr, listener);
  thesis_release(host);
  check(thesis_net_live_handles() == baseline, "task test returns registry to baseline");
  check(thesis_net_live_storage() == baseline, "cancelled receive releases operation lease storage");
}
}

int main() {
  check(thesis_task_cancel_token() == nullptr, "native caller has no task cancellation token");
  churn();
  closeReceiving();
  deadlines();
  cancellationAndParking();
  thesis_drain();
  std::printf("network resource tests: %d failures\n", failures);
  return failures ? 1 : 0;
}
