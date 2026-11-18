#include "channel.h"
#include "task.h"
#include "trap.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <vector>

namespace {

std::atomic<int64_t> liveChannels{0};

/// 阻塞时多久查一次取消位。2ms 是「取消看起来是立刻的」与「不空转」的折中：
/// 6.1 一个任务一个线程，没有调度器可以唤醒它，只能轮询。
constexpr auto kCancelPoll = std::chrono::milliseconds(2);

struct ThesisChannel {
  std::mutex mutex;
  std::condition_variable notEmpty;
  std::condition_variable notFull;
  std::vector<char> buffer;  // capacity * elementSize 的环形缓冲
  int64_t capacity = 0;
  int64_t head = 0;
  int64_t count = 0;
  int64_t elementSize = 0;
  bool closed = false;
  ThesisChannelDrop drop = nullptr;
};

[[noreturn]] void channelTrap(const char *reason) noexcept {
  thesis_trap(reason, nullptr, 0, nullptr);
}

char *slotAt(ThesisChannel *channel, int64_t index) noexcept {
  return channel->buffer.data() + index * channel->elementSize;
}

}  // namespace

extern "C" void *thesis_channel_new(int64_t capacity, int64_t element_size,
                                    ThesisChannelDrop drop) noexcept {
  if (capacity < 1) channelTrap("通道容量必须 ≥ 1");
  if (element_size < 0) channelTrap("通道元素大小非法");
  auto *channel = new (std::nothrow) ThesisChannel;
  if (!channel) channelTrap("内存耗尽");
  channel->capacity = capacity;
  channel->elementSize = element_size;
  channel->drop = drop;
  try {
    channel->buffer.resize(static_cast<size_t>(capacity * element_size));
  } catch (...) {
    delete channel;
    channelTrap("内存耗尽");
  }
  liveChannels.fetch_add(1, std::memory_order_relaxed);
  return channel;
}

extern "C" int64_t thesis_channel_send(void *handle, const void *value) noexcept {
  if (!handle) channelTrap("send 拿到空通道句柄");
  auto *channel = static_cast<ThesisChannel *>(handle);
  std::unique_lock<std::mutex> lock(channel->mutex);
  for (;;) {
    if (channel->closed) return 0;
    if (channel->count < channel->capacity) {
      const int64_t tail = (channel->head + channel->count) % channel->capacity;
      if (channel->elementSize > 0)
        std::memcpy(slotAt(channel, tail), value, static_cast<size_t>(channel->elementSize));
      ++channel->count;
      channel->notEmpty.notify_one();
      return 1;
    }
    if (thesis_task_cancelled()) return 0;
    channel->notFull.wait_for(lock, kCancelPoll);
  }
}

extern "C" int64_t thesis_channel_recv(void *handle, void *out) noexcept {
  if (!handle) channelTrap("recv 拿到空通道句柄");
  auto *channel = static_cast<ThesisChannel *>(handle);
  std::unique_lock<std::mutex> lock(channel->mutex);
  for (;;) {
    if (channel->count > 0) {
      if (channel->elementSize > 0)
        std::memcpy(out, slotAt(channel, channel->head), static_cast<size_t>(channel->elementSize));
      channel->head = (channel->head + 1) % channel->capacity;
      --channel->count;
      channel->notFull.notify_one();
      return 1;
    }
    if (channel->closed) return 0;
    if (thesis_task_cancelled()) return 0;
    channel->notEmpty.wait_for(lock, kCancelPoll);
  }
}

extern "C" void thesis_channel_close(void *handle) noexcept {
  if (!handle) return;
  auto *channel = static_cast<ThesisChannel *>(handle);
  {
    std::lock_guard<std::mutex> lock(channel->mutex);
    channel->closed = true;
  }
  channel->notEmpty.notify_all();
  channel->notFull.notify_all();
}

extern "C" void thesis_channel_destroy(void *handle) noexcept {
  if (!handle) return;
  auto *channel = static_cast<ThesisChannel *>(handle);
  thesis_channel_close(channel);
  // 取空之后剩下的值由编译器生成的 drop 释放。这里不必加锁：调用方在
  // 函数出口，子任务已经 join 完，没有别人还看着这个通道。
  if (channel->drop != nullptr) {
    while (channel->count > 0) {
      channel->drop(slotAt(channel, channel->head));
      channel->head = (channel->head + 1) % channel->capacity;
      --channel->count;
    }
  }
  delete channel;
  liveChannels.fetch_sub(1, std::memory_order_relaxed);
}

extern "C" int64_t thesis_live_channels() noexcept {
  return liveChannels.load(std::memory_order_relaxed);
}
