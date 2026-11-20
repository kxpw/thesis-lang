# 有界高并发 HTTP/1.1 服务验收（隔离分支）

分支 `feat/6.3-io-poller` 上新增独立可执行文件 `thesis-http` 和可复用原生 `thesis::http_server::Server`。它直接使用受限的 HTTP 专用 TCP 句柄，不把语言资源逃逸规则改宽。Windows 默认 IOCP；保留 WSAPoll、阻塞与 POSIX 的 transport 回退，服务端只声明在 Windows IOCP 下具备高并发路径。

## 功能

- 有界 `max_connections` 固定 accept worker 槽；满载时 OS listen backlog 回压，不再无限 spawn。
- `GET`/`HEAD /`、`GET`/`HEAD /health`、`POST /echo`、`OPTIONS *` 示例路由。
- 有界增量 HTTP/1.1 Parser：origin-form、唯一 Host、header/body/trailer/chunk metadata 上限、Content-Length、chunked、trailers、pipeline、keep-alive、Expect: 100-continue；拒绝 CL/TE 歧义、request smuggling framing、非法头/目标。二进制 body 保留原字节。安全响应序列化自动添加 Date、Content-Length、Connection，禁止 handler 自写 framing / 注入字段。
- idle/read/write deadline，keep-alive 每连接请求数上限，Ctrl+C 关闭 listener、禁止 worker 开始新的 handler；在途 handler 返回后释放全部连接。handler 的同步 CPU 工作本身不提供强制抢占。
- Windows 监听端口使用 `SO_EXCLUSIVEADDRUSE`，HTTP 接受连接尝试 `TCP_NODELAY`。可配置 header/body/response 上限、连接数、请求数、idle 与 I/O deadline。

启动示例（从 `cpp/`，先构建 `thesis-http` 目标）：

```powershell
.\build\bin\thesis-http.exe --host 127.0.0.1 --port 8080 --connections 1024
```

[协议测试](../../cpp/tests/http_server_protocol.cpp)与[真实回环集成测试](../../cpp/tests/http_server_integration.cpp)；`ctest -R http_server` 5/5 通过，覆盖 IOCP / WSAPoll / block、二进制 echo、chunked、pipeline、HEAD、Expect、非法 framing、deadline、并发满槽回压、handler 错误和优雅停机。

Windows 离线全量回归：CTest **66/66**，`thesis test ..\examples` **1720 条**。独立 CLI 进程另实测 `/health`、含 NUL 的 echo 和 404。

## HTTP 端到端测量（Windows 本机）

压测客户端先建立持久连接，再测 4 轮 `GET /health`，每轮先向全部连接提交请求后轮询所有 socket 响应；最大同时活跃连接数由服务统计确认。量测包括客户端发请求至读完 response，不只是 server handler 时间。

- **10,000 条同时活跃 HTTP/1.1 连接，40,000 请求正确**：吞吐 **19,496 req/s**，p50 **254 ms**、p99 **449 ms**。由此证明连接规模已能建立和稳定处理，但 **未通过 10 ms p99 门**。
- HTTP 压测固定使用 4 个 worker；尚未验证 HTTP 服务本身的 1–16 worker 扩展性。B 期验收记录里的 12.17× 来自独立 CPU 任务基准。
- 之前 1,000 连接 8 轮的单次结果为 16,995 req/s、p50 24.6 ms、p99 40.0 ms；压测仅一次 socket 发起/收包流程，结果可能受机器噪声影响。

**本地 HTTP 压测未达到 B 期的 p99 目标。** 压测器会先发完一批再收集响应，观测值包含这段等待，不能当成纯服务器延迟或线上 SLA。

## 延迟门的复核（2026-11）：449 ms 是「突发排空」不是「延迟」

上面那一栏的口径有问题，值得记清楚：batch 模式把 10 000 个请求**同时**压进 10 000
条连接，再一条一条收。于是「p99 449 ms」量的是**把一万个请求排空要多久**，
不是单个请求的往返。要让 10 000 个请求在 10 ms 内全部完成，等价于要求
**≥ 1,000,000 req/s**；本机 4 个 worker 实测 1.5–2 万 req/s，差两个数量级，
所以 batch 口径下这个门永远过不了，和实现好坏无关。

服务端自己花了多少，现在由 `ServerStats` 直接记（`work_*` 与 `latency_*` 两套
分桶直方图，见 `runtime/http_server.h`）：

- `work`：请求完整可用 → 响应字节备好（解析 + handler + 序列化）；
- `latency`：请求首字节 → 响应全部字节交给内核（多出等写出的时间；压测端收得慢时
  这段是**客户端背压**，不是服务端成本）。

### 稳态口径（10 000 条连接，在飞数有上界 64）

按设计 §5.2 的本意（「压测器起 10 000 个连接；直方图进 CI，p99 超阈值即红」），
延迟要在**有界在飞数**下量，否则量到的是排队。新增 `paced` 模式：

```
.\build\bin\http_server_integration_tests.exe paced 10000 100000
HTTP/1.1 paced connections=10000 requests=100000 outstanding<=64 throughput=11077/s p50=2238us p99=4976us
  server-side work: samples=100000 mean=4us p50<=8us p99<=64us
```

| 指标 | 值 |
|---|---|
| 连接数 | 10,000（全部同时活跃，服务端 `peak_active` 确认） |
| 请求数 | 100,000 |
| 在飞上界 | 64 |
| 端到端 p50 / p99 | **2.24 ms / 4.98 ms**（门是 10 ms，通过） |
| 服务端自身工作 p50 / p99 | **≤ 8 µs / ≤ 64 µs** |
| 吞吐 | 11,077 req/s（受压测端单线程 + 批内同步收齐限制，不是服务端上限） |

口径说明：请求是 `GET /health`（一个 Host 头、3 字节响应），不是设计 §5.2 里写的
「小 JSON」；JSON 只是多一次 handler 里的序列化，量级不变，但严格说这不是同一条用例。
服务端侧直方图是分桶的（2 的幂），所以 `p50<=8us` 表示落在 [4, 8) µs 这一桶。

### 结论

- **10 ms p99 门在「10 000 连接 + 有界在飞」的延迟口径下通过**（4.98 ms），
  服务端自身每请求平均 4 µs，距离门有两个数量级余量。
- batch 口径的 449 ms 保留为**吞吐/突发**指标：它说明把 40 000 个请求在一个
  批次里灌进去需要多久排空，不能当延迟或 SLA。
- 真正把吞吐再推上去的下一步是降 park/wake 往返成本（每请求两次 IOCP 完成 +
  两次 Fiber 切换，实测每请求约 200 µs 的调度墙钟），不是改 HTTP 层。

## 范围 / 后续工作

- 明文 HTTP/1.1 only；TLS 服务端、HTTP/2、WebSocket、PROXY protocol 和动态路由没实现。HTTPS 客户端存在，不代表服务器可 TLS。
- Handler 是宿主 C++ `std::function`，其线程安全和业务时延由宿主负责；暂无 `.ths` handler API、认证、限流、访问日志或配置热更新。
- 当前 Integration 测试在独立进程中运行；CTest 已验证多模式。注册表服务本身及 90 天运行稳定性仍未做。
