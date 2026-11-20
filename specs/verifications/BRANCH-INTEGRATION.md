# 分派分支的整合与排除记录

状态：**17 个本地分支里 16 个的尖端已是主集成分支的祖先；剩下 1 个明确不合并。**

本文件记录把并行分派产生的本地分支合进主集成分支的过程、实测数字，以及唯一
被排除的那个分支为什么排除。基线 `70145a8`（`main`），终点 `f4f395c`。

## 1. 合并清单

8 次合并提交，按落地顺序；「第二父提交」就是被合入分支的尖端。

| 合并提交 | 合入内容 | 第二父提交 |
|---|---|---|
| `4b98339` | 6.3 M:N 调度器（Fiber 栈 + 任务控制块 + park/wake） | `24931f6` `feat/6.3-mn-scheduler` |
| `64cb138` | 6.3 分批释放（256 对象 / 64 KiB 预算） | `d2ca3f9` `feat/6.3-release-batching` |
| `44c2065` | 6.2 HTTP 客户端（`http_get` / `http_post` + 假 Net 预置响应） | `281f912` `feat/6.2-http-client` |
| `bbe0cd6` | 6.2 TLS 客户端（Windows SChannel + 系统根证书校验） | `a5e4047` `feat/6.2-tls-client` |
| `6300617` | FFI 不透明句柄（`ForeignHandle`） | `d52b4b9` |
| `1a586c0` | 流式文件 I/O（`FileReader` / `FileWriter`） | `1d1f70d` |
| `dbf8a7d` | 线性时间正则库（`regex_*` 三内建） | `8b7c3c1` |
| `f4f395c` | 有界通道 + `join_until` 接入 M:N | `0c6979d` |

IOCP 那条线不是合并进来的，而是**直接长在主集成线上**（`4481c16` 非阻塞轮询 →
`d31f940` IOCP → `60e2fd5` 有界 HTTP/1.1 服务端）。因此 `feat/6.3-io-poller` 与
`refactor-concurrency-io` 都指向 `60e2fd5`，本来就在终点里。

合并期间修掉的两处真问题：

- 导入模块的内建错误枚举必须按 `$mN$` 前缀取名（`builtinEnumName`），否则
  第二次导入同一个模块就红 —— `module_tests` 抓到的；
- `examples/streams.ths` 没过 formatter 门（退出码 `0xc0000409`），格式化后通过。

## 2. 终点的验证（`f4f395c` 实测）

| 门 | 命令 | 结果 |
|---|---|---|
| 构建 | `cd cpp && build.cmd` | 退出 0；`ninja: no work to do`（产物与提交一致） |
| CTest | `ctest --output-on-failure` | **69/69 通过**，总耗时 221.64 s |
| 语言示例 | `cd cpp && thesis test ..\examples` | **1,806 个例子通过** |
| 并发专项 | `concurrency_tests`，三种模式 | 默认 M:N / `THESIS_WORKERS=1` 单 worker / `THESIS_VIRTUAL_STACK=0` 线程回退，均 `all checks passed` |

两个坑值得记下来，都是「在错误的库目录里跑」造成的假红：

- 示例必须从 `cpp/` 跑。`replay_fs` / `replay_console` 的磁带路径
  （`fixtures/tapes/…`）相对**工作目录**解析，在仓库根目录跑会假红 10 条。
- `concurrency_tests` 同理（它自己再起 `thesis run examples/channels.ths`），
  在 `cpp/build` 里跑会假红 1 条。

TLS 相关测试在离线模式下跑（`THESIS_TLS_ONLINE=0`），真套接字那部分只覆盖 Windows。

## 3. 排除的分支：`worktree-agent-general-purpose-7d5df9ae`

**不合并。** 尖端 `06fc273`，分叉点 `70145a8`，三个提交合计 +2065 / −8。

它与已合并的 `feat/6.2-http-client`（`281f912`）是**同一功能的两个版本**，
而且是被取代的更早版本 —— 没有 TLS：

| 判据 | 该分支（`06fc273`） | 当前终点（`f4f395c`） |
|---|---|---|
| `cpp/runtime/http.cpp` | 600 行，`#include "net.h"`，不引 `tls.h` | 677 行，`#include "tls.h"`，`https` 走 SChannel |
| TLS | 只在注释里写「阻塞点」 | `runtime/tls.cpp` + `tls.h`：`thesis_tls_connect` / `_send` / `_recv` / `_close` |
| 假网络预置 | `thesis_fake_net_response` + `thesis_fake_net_lookup`，在 `runtime/net.cpp` | `thesis_fake_net_response_put`，在 `runtime/http.cpp` |
| `runtime/net.cpp` | 含假网络查表两函数 | 不含（职责已挪进 `http.cpp`） |
| 接线点 | 改 `emit_calls.cpp` / `emit_internal.h` / `imports.cpp` / `parser.cpp` / `types.h` / `types_call.cpp` | 独立 `emit_http.cpp` + `emit_net.cpp` |

合并它同时造成两件坏事：把 `http.cpp` 回退成无 TLS 的版本；让
`thesis_fake_net_*` 在 `net.cpp` 与 `http.cpp` 里出现两份定义。分支原样留在
工作树里，随时可查。

它顺带的两份文档 `specs/http-client-design.md`、`specs/verifications/HTTP-CLIENT.md`
描述的正是被取代的那版设计，**同样不搬** —— 搬过来等于给现状配一份错的说明。

## 4. 主工作树未提交改动的保留

`F:\thesis-lang` 上有一批与本次整合无关、**有意**不提交的改动：editor / vscode 资源、
web favicon、`specs/co-concurrency-io.md`、`thesis-website/`、`.github/workflows/cli-release.yml`、
`tools/make-icons.js`。快进用 `git merge --ff-only --no-overwrite-ignore`，前后逐项
比对过，未覆盖、未提交。

## 5. 合并不等于验收通过

上面的数字只说明**整合没有破坏东西**，不说明目标达成。`specs/STATUS.md` 里
6.1 的确定性调度器 / TSan / mimalloc、6.3 的跨平台 I/O 与延迟、内存两道门仍是真缺口，
不能因为分支合完了就当成完成。
