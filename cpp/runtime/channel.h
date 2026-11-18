#pragma once

// 有界通道（并发 B 期切片）的运行期原语。
//
// 语言形状见 specs/concurrency-syntax-design.md §1.2 / §1.3 规则七到九：
//
//   channel::<T>(capacity) -> Channel<T>   容量 ≥ 1 的编译期常量
//   send(ch, v) -> Bool                    满了就等；通道已关返回 0 (false)
//   recv(ch)  -> Option<T>                 空了就等；已关且取空返回 0 (None)
//   close(ch) -> Unit                      幂等；只有创建者能调
//
// 所有权：`send` 把值**按字节**拷进环形缓冲，那一份引用的所有权同时交给
// 通道（编译器在发送前已对对象图调用过 `thesis_share`，所以它是共享的）。
// `recv` 把字节拷到调用方的槽里，并把所有权一起交出去。通道被销毁时，
// 缓冲里剩下的值由编译器生成的 `drop` 回调按类型释放 —— 运行期不认识
// thesis 的类型，只认识「怎么释放一个元素」这一个函数指针。
//
// 取消：阻塞在 send / recv 上的任务每 2ms 查一次自己的取消位
// （`thesis_task_cancelled`）。被取消时 `send` 立即返回 0、`recv` 立即返回 0，
// 也就是设计稿规则十三说的「通道没了」。这也是 A 期唯一能被取消打断的阻塞点
// （能力调用的 `Cancelled` 变体还没有加，见 specs/verifications/CONCURRENCY-B.md）。

#include <cstdint>

extern "C" {

/// 元素析构：通道销毁时对缓冲里剩下的每个值调用一次。
using ThesisChannelDrop = void (*)(void *value);

/// 创建一个容量为 `capacity` 的有界通道。`capacity < 1` 或 `element_size < 0`
/// 是运行时错误（类型检查已经拒绝，走到这里说明编译器有缺陷）。
void *thesis_channel_new(int64_t capacity, int64_t element_size,
                         ThesisChannelDrop drop) noexcept;

/// 发送一个值（`value` 指向编译器准备的值槽）。返回 1 = 已送达，0 = 通道已关
/// 或被取消。返回 0 时值槽里的所有权仍在调用方，由编译器释放。
int64_t thesis_channel_send(void *channel, const void *value) noexcept;

/// 接收一个值到 `out`。返回 1 = 拿到值（所有权随之转移），0 = 已关且取空
/// 或被取消。
int64_t thesis_channel_recv(void *channel, void *out) noexcept;

/// 关闭通道：之后所有 send 返回 0，阻塞中的 recv 立刻拿到剩余值或 0。
/// 幂等。通道对象仍然有效，缓冲区里剩余的值还能被 recv 取走。
void thesis_channel_close(void *channel) noexcept;

/// 销毁通道：先关闭，再对缓冲里剩下的值调用 drop，最后释放。只能由创建它的
/// 函数在出口调用（此时它的子任务都已经 join 完）。空句柄是 no-op。
void thesis_channel_destroy(void *channel) noexcept;

/// 进程里还活着的通道数（测试用；正常程序在函数出口应为 0）。
int64_t thesis_live_channels() noexcept;
}
