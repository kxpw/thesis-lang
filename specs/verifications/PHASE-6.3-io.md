# 6.3 B 期：Windows TCP IOCP 与回退

Windows `Net` 默认使用完成端口及 overlapped `AcceptEx`、`ConnectEx`、`WSARecv`、`WSASend`。语言调用仍是同步形状；任务等待时挂起，普通调用线程使用条件变量。`THESIS_IO=poll` 选择非阻塞 Winsock + WSAPoll；`THESIS_IO=block` 选择原阻塞调用，不启动 I/O 线程。假网络不经过这两个异步后端，非 Windows 仍走原阻塞路径。

- 在句柄锁内投递异步操作，挂起时不持锁。内核取完缓冲区后，完成线程取走包并唤醒任务；同步成功也消费一个完成包。IOCP 计数用于证明测试取到了真实完成包。
- 接收截止时间在完成线程中用有序表管理；`CancelIoEx` 请求取消指定操作，但仍须等待真实完成包才能释放操作内存。关闭先在锁内标记句柄，再 `closesocket`，后者取消同一 socket 上的挂起操作，无需扫描全局表。测试覆盖接收超时、关闭时挂起接收，以及三种模式同规模回环。
- 裸 `getaddrinfo` 仍会阻塞。接收超时目前是 C 运行时接缝，不是语言级超时参数；服务端 IOCP 不意味着实现了 `join_until` 或通用任务取消。关闭释放 OS socket，但目前保留 arena 中的句柄元数据。

## 验证

Windows MSVC 测试分别覆盖 IOCP、WSAPoll 和阻塞回退各 300 条回环，单 worker 在接收挂起时可以运行发送任务，以及超时、关闭边界。MinGW 的额外本地探针覆盖关闭挂起的 accept、关闭回压中的 send、关闭后的 EOF、shutdown 取消挂起的 recv。

规模、接收 p99、A/B 回归和 CPU 吞吐见 [PHASE-6.3-B.md](PHASE-6.3-B.md)。Windows CI 的 `concurrency_b_perf` 手动参数开启 10,000 挂起接收、p99 < 10 ms 的子测试；常规运行覆盖 1,000 挂起接收，不启用 10k 的硬墙钟限制。该门不等同于端到端 HTTP 服务的 SLA。

历史：`4481c16` 原先的 Windows 方案只有 WSAPoll，已经保留作回退。那一轮定位到多个线程同时扩张句柄容器，以及批量窃取可能迁移已绑定 Fiber；两处均已修复。旧 WSAPoll 的测量不能当成当前 IOCP 成绩。
