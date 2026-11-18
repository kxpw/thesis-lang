#pragma once

// `Env` 能力（ROADMAP 7.6）的运行期原语。设计见 specs/automation-design.md §3。
//
// `Env` 从 2.1 起就在能力表里（ROADMAP-DETAIL §9 的内建类型名），但一直是
// **占位名**：它没有消费者，`env_get(name)` 是 1.9 写的纯内建，所以
// 「没有能力形参的函数是纯的」这句话一直有一个例外。7.6 把它关掉：
// `env_get(env, name)` 走能力那一侧，`Env` 从此要么是真 OS 环境
// （`null`），要么是假句柄（非 null，一张宿主表）。
//
// 三个原语 + 一个合流入口。合流放在运行期、不放在发射层，理由和 4.5 的
// `thesis_process_run_raw` 一样：**真假之分是一个机器字是不是 null**，
// 这是运行期的事；发射器只负责「一个指针进、一个指针出」。

#include <cstdint>

extern "C" {
/// `fake_env()`：造一张空的假环境表。返回的指针非 null —— 这就是「假」的标记。
///
/// 空表里**每个名字都是「未设置」**（返回 null），和空的 `fake_fs`、
/// 空的 `fake_process` 同一个约定：假能力是 example 的**输入**。
void *thesis_fake_env_new() noexcept;

/// `fake_env_var(env, name, value) -> Env`：预置一条变量，返回同一个句柄。
///
/// 和 `thesis_fake_fs_put` / `thesis_fake_process_put` 一样，让发射器把它当
/// 一次自更新（`let env = fake_env_var(env, "K", "V")` 的写法才成立）。
/// 名字的**比较规则跟平台**（Windows 不区分大小写、POSIX 区分），理由在设计稿
/// §3.4：真假两个 `Env` 对同一个名字要给同一个答案（2.1 标准④「真假一致」）。
void *thesis_fake_env_var(void *env, const void *name, const void *value) noexcept;

/// `env_get(env, name) -> Option<Text>` 的合流入口。
///
/// `env == null`（真能力）→ 读本进程的环境，未设置返回 `null`；
/// `env != null`（假句柄）→ 查那张宿主表。
/// 两边都返回**持有一份引用**的 `Text` 或 `null`；`null` 就是 `Option.None`，
/// 空串是 `Some("")`（1.9 的裁定）。
void *thesis_env_lookup(void *env, const void *name) noexcept;
}