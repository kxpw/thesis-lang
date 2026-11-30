# 标准库与特性状态（机器可读）

这份表的唯一目的是让「文档说不支持、代码里其实有」这种漂移在 CI 里失败。

读法：下表被一对 `STDLIB-STATUS` HTML 注释包住（注释标记只出现在表的两端），每行三列，
用 `|` 分隔；第二列是编译器内建名（多个名字用 `, ` 分隔——解析器按逗号切），第三列只能是
`available` / `partial` / `absent`：

- `available`：名字都在编译器内建表里（`cpp/src/thesis/imports.cpp` 的 `builtinNameSet()`、
  `numeric_builtins.h`、`service_builtins.h`、`collections.h`），且行为可用。
- `partial`：名字在，但有明确边界；边界逐条写在表后的正文里。
- `absent`：明确还没做；这一行的第二列写占位词（不是真实内建名），CI 会核对这一点。

覆盖规则：`builtinNameSet()` / `numeric_builtins.h` / `service_builtins.h` / 集合内建里出现的
每一个内建名都必须在表中至少出现一次。唯一排除项是五个构造名（`Ok`、`Err`、`Some`、`None`、
`none`）和全部 `fake_*` 构造函数，脚本自动跳过它们。

本文件不是设计稿：[cpp/docs/stdlib2.md](stdlib2.md)、[service-codecs.md](service-codecs.md)、
[tls-service.md](tls-service.md)、[numeric.md](numeric.md) 与自动生成的
[`docs/stdlib/builtins.md`](../../docs/stdlib/builtins.md) 才是逐条的语义说明。

<!-- BEGIN STDLIB-STATUS -->
| 特性 | 内建名 | 状态 |
|---|---|---|
| 控制台输出 | println, eprintln | available |
| 控制台输入 | read_line | available |
| 文件读写 | fs_read, fs_read_bytes, fs_write, fs_append, fs_list, fs_exists | available |
| 文件系统变更 | fs_remove, fs_rename, fs_mkdir, fs_stat | available |
| 流式文件 | fs_open_read, fs_open_write, fs_open_append, fs_read_chunk, fs_read_line, fs_write_bytes, fs_close | available |
| 路径 | path_join, path_name, path_match | available |
| 环境变量 | env_get | available |
| 文本 | len, text_len, text_slice, text_contains, text_from_int, text_to_int, text_lines, text_split, text_join, text_trim, text_starts_with, text_ends_with, text_find, text_replace, text_upper, text_lower, text_chars, text_bytes, text_from_bytes, text_from_bytes_range, text_from_codepoint | available |
| 字节 | bytes_at, bytes_slice | available |
| 列表 | list_get, list_append, list_set, list_slice, list_concat, list_reverse, list_sort, list_sort_by, list_has | available |
| 映射 | map_new, map_put, map_remove, map_has, map_get, map_keys, map_values | available |
| 集合 | set_new, set_add, set_remove, set_has | available |
| 集合类型名（不是可调用内建） | Map, Set | available |
| 数值转换 | float_from_int, int_from_float, text_from_float, text_to_float | available |
| Decimal 定点数 | decimal_from_text, decimal_from_int, text_from_decimal, int_from_decimal, decimal_round, decimal_unwrap | partial |
| BigInt 任意精度整数 | bigint_from_int, bigint_from_text, text_from_bigint, bigint_to_int, bigint_add, bigint_sub, bigint_mul, bigint_div, bigint_rem, bigint_negate, bigint_compare, bigint_unwrap | partial |
| FloatArray 定型数组 | floatarray_new, floatarray_from_list, floatarray_to_list, floatarray_get, floatarray_set, floatarray_slice, floatarray_sum, floatarray_mean, floatarray_bytes_view | partial |
| 时间 | now_seconds, now_millis, sleep_seconds, format_time | partial |
| 子进程 | run_process | partial |
| 正则 | regex_match, regex_find, regex_replace | available |
| JSON 派生解码 | json_decode | available |
| TCP 网络（阻塞 IPv4） | net_listen, net_local_port, net_accept, net_connect, net_send, net_recv, net_close | partial |
| HTTP 客户端 | http_get, http_post | partial |
| HTTP 服务端（含 TLS） | http_serve, http_serve_with_fs, http_serve_tls, http_serve_tls_with_fs | partial |
| 并发任务 | join, join_until | available |
| 有界通道 | channel, send, recv, close | partial |
| 录制重放 | replay_fs, replay_console | partial |
| 压缩 | gzip_compress, gzip_decompress, zstd_compress, zstd_decompress | available |
| 加密 | crypto_sha256, crypto_seal, crypto_open, crypto_random_bytes, crypto_password_hash, crypto_password_verify | available |
| HTTP/2 | HTTP/2 | absent |
| Parquet / Arrow | Parquet | absent |
| 远程注册表与版本求解 | registry | absent |
| 双向 TLS 与 0-RTT | mTLS | absent |
| epoll / kqueue 平台验证 | epoll/kqueue | absent |
| WebAssembly 目标 | WebAssembly | absent |
<!-- END STDLIB-STATUS -->

## `partial` 的边界

### HTTP 客户端（`http_get` / `http_post`）

- **有**：HTTP/1.1，明文与 `https`；单次响应上限 8 MiB（`kMaxResponseBytes`），总截止 30 秒；
  进程内有界 keep-alive 连接池（空闲上限 32，只复用「完整、自界定」的响应；幂等 GET 在复用连接
  上失败且还没收到响应时重试一次）；`chunked` 响应会解码（`Transfer-Encoding` 与
  `Content-Length` 冲突是 `BadResponse`）。
- **没有**：跟随重定向（3xx 原样返回）、自动 gzip/zstd 解压（响应体原样，调用方自己用
  `gzip_decompress` / `zstd_decompress`）、HTTP/2、HTTP 代理、cookie 管理。
- **TLS**：`https` 在 Windows 走 SChannel（系统根证书 + 主机名校验），在 POSIX 走运行期内置的
  Mbed TLS 3.6.8 引擎（显式信任根，缺根失败关闭）；握手/证书失败是 `HttpError.Tls`，不假装成功。
  **POSIX 的 TLS 路径未在本机实跑**，靠 CI（见 [tls-service.md](tls-service.md)）。客户端不做
  会话复用、不暴露 mTLS 或 0-RTT。

### HTTP 服务端（`http_serve*`）

- `http_serve` / `http_serve_with_fs` 是 HTTP/1.1（Windows IOCP 与 POSIX poller 两套）；
  `max_requests` 是正请求上限（0 = 持续服务），`handler` 是编译进来的 thesis 闭包。
- `http_serve_tls` / `http_serve_tls_with_fs` 用同一套跨平台 Mbed TLS 引擎，证书链与私钥是显式
  `Bytes` 参数（各上限 1 MiB）；服务端**不要求**客户端证书（没有 mTLS），没有 HTTP/2 ALPN、没有 0-RTT。
- POSIX 的 epoll/kqueue 路径已写（`runtime/poller_posix.cpp`）但**本机没跑过**。

### TCP 网络（`net_*`）

- 只有**阻塞 IPv4 TCP**（`AF_INET` + `SOCK_STREAM`）：没有 IPv6、没有 UDP、没有语言层的
  非阻塞/多路复用 API；`Listener` / `Connection` 是资源，按求值作用域关闭，不能返回或存起来。
- 跨任务并发靠 6.3 的 M:N 调度与 poller，不改变上面的 API 形状。

### 时间（`now_*` / `sleep_seconds` / `format_time`）

- 只有「读现在」与「按格式串打印」：**没有**把文本解析成时刻、没有指定时区的参数
  （真时钟按本机时区，假时钟固定 UTC）、没有日历运算。
- `format_time` 的格式串是 `strftime` 语义，输出上限 8192 字节，写不下是
  `TimeError.InvalidFormat`，不静默截断。

### 子进程（`run_process`）

- 跑完**一次性**读回：没有流式输出、没有给子进程喂 stdin、没有信号与超时控制。
- 实现是「命令 + 重定向到临时文件」经 `_popen`（Windows `cmd.exe /c`、POSIX `sh -c`），
  所以 `a && b` 只重定向 `b`（shell 语义）；非零退出码是 `Ok`，不是 `Err`。

### Decimal / BigInt / FloatArray

- `Decimal`：定点、**scale 固定 4**、打印永远 4 位小数；没有字面量语法、没有 `%`、没有
  inf/NaN；除零是陷阱，与 `BigInt` 的「除零是值」故意不一致。
- `BigInt`：任意精度但乘法是教科书 `O(n·m)`（明确不做 Karatsuba/FFT），不做素数判定与模幂；
  运算全是函数（`bigint_add` 等），没有对应运算符；除零是 `Err(BigIntError.DivideByZero)`。
- `FloatArray`：只有 `FloatArray` 一种定型数组（没有 `IntArray` / `Array<T>` / 泛型数组），
  长度是运行期的值，不能作 `Map` 键 / `Set` 元素。

### 有界通道（`channel` / `send` / `recv` / `close`）

- 容量必须是**编译期常量**且 ≥ 1；`close` 幂等、只有创建者能调；通道销毁时缓冲里剩下的值按
  元素类型释放。
- 等待会被取消打断（`send` / `recv` 返回 0 / `None`）；M:N 任务里挂起、一对一线程后端每 2 ms
  查一次取消位。

### Json 派生（`Json` / `json_decode`）

- **有**：`enum T derive Json` 生成普通 trait 方法 `Json.encode(self) -> Text`；解码走内建
  `json_decode::<T>(text) -> Result<T, JsonDecodeError>`。只支持**非泛型具名枚举**；编码不输出
  空格、字段按声明顺序，结果确定；解码严格——未知变体、缺字段、多字段、类型不符都是 `Err`，不是陷阱。
- **没有**：任意 JSON 值（`Null` / `Object` / `Array`）的通用表示，仍用
  [`examples/json.ths`](../../examples/json.ths) 的用户级库；泛型枚举派生。

### 录制重放（`replay_fs` / `replay_console`）

- v1 只覆盖 `Fs` 六种操作与 `Console.read_line`；HTTP 磁带与交错种子只有边界设计，没有实现。
  错序/缺项/坏磁带是**运行时陷阱**（`thesis_trap`，没有单独的诊断码）。

## `absent` 行的口径

- `HTTP/2`、`Parquet`、`registry`、`mTLS`、`WebAssembly`：功能级缺口，见
  [ROADMAP.md](../../ROADMAP.md) 的阶段 6/8 与 §10。
- `epoll/kqueue`：特指 **POSIX 适配的平台验证**没做（代码在 `runtime/poller_posix.cpp`，
  本机只有 Windows 实跑过），不是没有这份代码。

## 语言特性（不占内建名，单独列出）

这些不是内建函数，所以不进上面的机器表；状态用同一套三值：

| 特性 | 语法/入口 | 状态 |
|---|---|---|
| 列表与 Map 遍历 | `for item in items`、`for k, v in m` | available |
| 值语义集合 | `List` / `Map` / `Set` 写时复制；栈、队列、双端队列、链表、树、图已在 1.8 删除 | available |
| 结构化并发 | `spawn` / `join` / `join_until` | available |
| 派生 | `enum T derive Eq, Show, Json`；解码 `json_decode::<T>` | partial（Json 只支持非泛型具名枚举；边界见上） |
| 单文件脚本 | 文件头 `#!dep`，`thesis run` / `thesis scripts` | available |
| 包与 git 依赖 | `thesis.toml` / `thesis.lock`，`thesis add` / `fetch` / `api-diff` / `docs` / `audit` | available |
| 安装与单文件发行 | `thesis new`、`thesis --version`、发行包（ROADMAP 2.8） | done（2026-11-29） |
| 独立 `namespace`、向上 `../` 导入、命名实参 | 语法层未开放（[LANGUAGE.md](../../LANGUAGE.md) §3.5.13） | absent |
