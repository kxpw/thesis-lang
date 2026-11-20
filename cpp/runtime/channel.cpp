#include "channel.h"
#include "sched.h"
#include "task.h"
#include "trap.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <new>
#include <vector>

namespace {

std::atomic<int64_t> liveChannels{0};

// 一对一线程后端没有调度器唤醒取消，只在阻塞时轮询取消位。
constexpr auto kCancelPoll = std::chrono::milliseconds(2);

struct ChannelWaiter {
  thesis::sched::WaitNode node;
  bool thread = thesis::sched::threadBackend();
  ChannelWaiter *prev = nullptr;
  ChannelWaiter *next = nullptr;
};

// 通道锁保护队列。节点属于等待者的栈，摘除和通知都在锁内完成。
struct WaitQueue {
  ChannelWaiter *first = nullptr;
  ChannelWaiter *last = nullptr;

  void push(ChannelWaiter &waiter) noexcept {
    waiter.prev = last;
    if (last) last->next = &waiter;
    else first = &waiter;
    last = &waiter;
  }

  bool remove(ChannelWaiter &waiter) noexcept {
    if (!waiter.prev && first != &waiter) return false;
    if (waiter.prev) waiter.prev->next = waiter.next;
    else first = waiter.next;
    if (waiter.next) waiter.next->prev = waiter.prev;
    else last = waiter.prev;
    waiter.prev = nullptr;
    waiter.next = nullptr;
    return true;
  }

  void wakeOne() noexcept {
    if (!first) return;
    auto &waiter = *first;
    remove(waiter);
    if (waiter.thread) {
      waiter.node.notified = true;
      waiter.node.cv.notify_one();
    } else {
      thesis::sched::notify(waiter.node);
    }
  }

  void wakeAll() noexcept {
    while (first) wakeOne();
  }
};

struct ThesisChannel {
  std::mutex mutex;
  WaitQueue readers;
  WaitQueue writers;
  std::vector<char> buffer;  // capacity * elementSize 的环形缓冲
  int64_t capacity = 0;
  int64_t head = 0;
  int64_t count = 0;
  std::size_t elementSize = 0;
  char emptySlot = 0;
  bool closed = false;
  ThesisChannelDrop drop = nullptr;
};

// 调用者持锁检查了通道条件。wait 可以收到先于挂起的通知。
// 若取消抢先发生且已有通知摘除了此节点，由调用者补唤醒下一位。
enum class WaitResult { Notified, Cancelled, CancelledAfterDequeue };

WaitResult waitFor(WaitQueue &queue, std::unique_lock<std::mutex> &lock) noexcept {
  if (thesis_task_cancelled()) return WaitResult::Cancelled;
  ChannelWaiter waiter;
  queue.push(waiter);
  bool notified;
  if (waiter.thread) {
    while (!waiter.node.notified && !thesis_task_cancelled())
      waiter.node.cv.wait_for(lock, kCancelPoll);
    notified = waiter.node.notified;
  } else {
    lock.unlock();
    notified = thesis::sched::wait(waiter.node, true);
    lock.lock();
  }
  const bool removed = queue.remove(waiter);
  if (notified) return WaitResult::Notified;
  return removed ? WaitResult::Cancelled : WaitResult::CancelledAfterDequeue;
}

[[noreturn]] void channelTrap(const char *reason) noexcept {
  thesis_trap(reason, nullptr, 0, nullptr);
}

char *slotAt(ThesisChannel *channel, int64_t index) noexcept {
  if (channel->elementSize == 0) return &channel->emptySlot;
  return channel->buffer.data() + static_cast<std::size_t>(index) * channel->elementSize;
}

int64_t tailIndex(const ThesisChannel &channel) noexcept {
  // 先比较再加，允许零字节元素的容量大于 INT64_MAX / 2。
  const int64_t untilWrap = channel.capacity - channel.head;
  return channel.count < untilWrap ? channel.head + channel.count : channel.count - untilWrap;
}

void popFront(ThesisChannel &channel) noexcept {
  if (++channel.head == channel.capacity) channel.head = 0;
  --channel.count;
}

}  // namespace

extern "C" void *thesis_channel_new(int64_t capacity, int64_t element_size,
                                    ThesisChannelDrop drop) noexcept {
  if (capacity < 1) channelTrap("通道容量必须 ≥ 1");
  if (element_size < 0) channelTrap("通道元素大小非法");
  auto *channel = new (std::nothrow) ThesisChannel;
  if (!channel) channelTrap("内存耗尽");
  channel->capacity = capacity;
  channel->drop = drop;
  if (element_size > 0) {
    const auto slots = static_cast<std::uintmax_t>(capacity);
    const auto bytes = static_cast<std::uintmax_t>(element_size);
    if (slots > channel->buffer.max_size() / bytes) {
      delete channel;
      channelTrap("通道缓冲区过大");
    }
    channel->elementSize = static_cast<std::size_t>(bytes);
    try {
      channel->buffer.resize(static_cast<std::size_t>(slots * bytes));
    } catch (...) {
      delete channel;
      channelTrap("内存耗尽");
    }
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
      if (channel->elementSize > 0)
        std::memcpy(slotAt(channel, tailIndex(*channel)), value, channel->elementSize);
      ++channel->count;
      channel->readers.wakeOne();
      return 1;
    }
    const auto waited = waitFor(channel->writers, lock);
    if (waited == WaitResult::Notified) continue;
    if (waited == WaitResult::CancelledAfterDequeue && !channel->closed &&
        channel->count < channel->capacity)
      channel->writers.wakeOne();
    return 0;
  }
}

extern "C" int64_t thesis_channel_recv(void *handle, void *out) noexcept {
  if (!handle) channelTrap("recv 拿到空通道句柄");
  auto *channel = static_cast<ThesisChannel *>(handle);
  std::unique_lock<std::mutex> lock(channel->mutex);
  for (;;) {
    if (channel->count > 0) {
      if (channel->elementSize > 0)
        std::memcpy(out, slotAt(channel, channel->head), channel->elementSize);
      popFront(*channel);
      channel->writers.wakeOne();
      return 1;
    }
    if (channel->closed) return 0;
    const auto waited = waitFor(channel->readers, lock);
    if (waited == WaitResult::Notified) continue;
    if (waited == WaitResult::CancelledAfterDequeue && channel->count > 0)
      channel->readers.wakeOne();
    return 0;
  }
}

extern "C" void thesis_channel_close(void *handle) noexcept {
  if (!handle) return;
  auto *channel = static_cast<ThesisChannel *>(handle);
  std::lock_guard<std::mutex> lock(channel->mutex);
  if (channel->closed) return;
  channel->closed = true;
  channel->readers.wakeAll();
  channel->writers.wakeAll();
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
      popFront(*channel);
    }
  }
  delete channel;
  liveChannels.fetch_sub(1, std::memory_order_relaxed);
}

extern "C" int64_t thesis_live_channels() noexcept {
  return liveChannels.load(std::memory_order_relaxed);
}
