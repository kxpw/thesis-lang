# 工作包 6.2：网络能力 `Net`

状态：**完成（2026-11-19）**。HTTP/2 / 连接池 / TLS 服务端**未实现**（§5）；
**HTTP 客户端与 TLS 客户端已由后续补交**：[PHASE-6.2-TLS.md](PHASE-6.2-TLS.md)。
真套接字与 TLS 只有 **Windows 分支实跑过**（§6、补交页 §3）。
设计稿 [net-design.md](../net-design.md) 先于实现合入，本页只写**实测**与**裁定**，
不抄设计稿里的计划。

## 范围

ROADMAP 6.2：「`Net`：TCP、TLS、HTTP 服务端。监听哪个端口、能连哪些主机，从签名和 `main`
里看得出来」。依赖 4.1（`extern fn` 的跨界约定）与 6.1（任务/通道）。

三条验收标准（ROADMAP-DETAIL §6.2）与它们落到哪里：

| 标准 | 落点 |
|---|---|
| ① HTTP/1.1 的一致性用例 | `examples/net-http.ths` 的**纯函数** `http_respond`（example 钉住请求行/头解析与响应构造）+ `cpp/tests/net.cpp` 的真套接字逐字节比对 |
| ② example 用假的 `Net` | `serve_once(fake_net(), fake_net_connection(…))` 走完整 accept → recv → send → close |
| ③ 能连哪些主机、监听哪个端口看得出来 | `HOST` / `PORT` 顶层 `const`，`main` 里只有一处 `net_listen`；`net_local_port` 的结果打印成 `listening 127.0.0.1:<port>` |

## 1. 落地的东西

| 部件 | 形状 | 行数 |
|---|---|---|
| `cpp/runtime/net.cpp` | 十一个运行期原语（七个 `net_*` + 四个 `fake_net*`）+ 假网络（`_WIN32` 走 Winsock2，其余平台的真路径返回失败） | 390 |
| `cpp/runtime/net.h` | 原语声明 + 原因码（0–9，`-1` = 成功） | 80 |
| `cpp/src/thesis/emit_net.cpp` | 七个 `net_*` 与四个 `fake_net*` 的发射（分派在 `emit_calls.cpp`） | 185 |
| `cpp/tests/net.cpp` | 运行时契约 + 真程序用例（`net_runtime` / `net_http` 两个 ctest 条目共用） | 492 |
| `examples/net-http.ths` | 纯函数 `http_respond` + `serve_once` / `serve_loop` + `main` | 159 |

**语言层**：

- `Net` 从占位能力名变成真能力；新增两个**资源**类型 `Listener` / `Connection`
  （`Ty::Kind::Resource`，一个 `ptr`，不参与引用计数）。句柄只能出现在 `let` 绑定、
  形参、实参、`match` 绑定四个位置，其余一律新诊断 **`T0475 ResourceEscapes`**
  （`codes.h` 在本包新增；`T0464` 已被 4.1 的 `ForeignFirstParam` 占用，见设计稿 §0.1）。
- 七个要 `Net` 的内建：`net_listen` / `net_local_port` / `net_accept` / `net_connect` /
  `net_send` / `net_recv` / `net_close`；四个假构造器 `fake_net` / `fake_net_incoming` /
  `fake_net_listener` / `fake_net_connection`。它们都在 `isIoBuiltinName` 那张表里 →
  纯函数里调是 `T0462`。
- `NetError` 十个无字段变体（`BindFailed` … `Cancelled`），**按需注入**（见到 `NetError`
  或任一 `net_*` / `fake_net*` 名字才合成声明），照 `IoError` 的先例。
- `net_close` 返回 `Unit`，不返回 `Result`：关闭已关闭的句柄是空操作，不为不会改变决策的
  失败开错误支（和 `fs_exists -> Bool` 同一个理由）。

**诊断夹具**（`cpp/fixtures/`，golden 加四条快照）：

| 夹具 | 码 | 触发 |
|---|---|---|
| `err-net-resource-return.ths` | `T0475` | `fn keep(…) -> Listener` 返回句柄 |
| `err-net-resource-container.ths` | `T0475` | `let xs = [conn]` 把句柄放进 `List` |
| `err-net-resource-closure.ths` | `T0475` | 闭包捕获 `conn` |
| `err-net-impure.ths` | `T0462` | 纯函数里调 `net_connect` |

## 2. 三条验收标准，逐条对着测试说

### ① HTTP/1.1 一致性用例

`http_respond(request: Text) -> Text` 是**纯函数**，它的 example 就是用例本身：

```text
GET /                 → 200 OK + "hello from thesis\n"（Content-Length: 18）
GET /health           → 200 OK + "ok\n"
GET /nope             → 404 Not Found + "not found\n"
POST /                → 400 Bad Request + "bad request\n"
空请求（""）           → 400 Bad Request + "bad request\n"
```

空请求那条同时走的是「没有 CRLFCRLF 就按坏请求回」那个分支；其余四条各自钉住一条 `when`。
例子之外还有两条只在函数体里成立、由真套接字测试间接覆盖的行为：请求行不是三段 → 400、
方法不是 `GET` → 400。

同一个函数在**三个地方**跑同一份代码，期望值只有**一份内容、物理上写在两处**
（`tests/net.cpp` 的 `kResponse` 与 example）——两侧独立编译，对不上就红：

1. example（假 `Net`，`thesis test` 里跑）；
2. `tests/net.cpp` 的同进程回环（`loopback_round_trip`）；
3. `tests/net.cpp` 起真进程 `thesis run examples/net-http.ths <port> --once`（`thesis_server_serves_http`），
   断言收到的字节**与 `kResponse` 逐字节相同**。

「一致性」在这里是可执行的：改一处响应格式而没改另一处，三处里至少一处会红。

### ② example 用假的 `Net`

`examples/net-http.ths` 的 24 条 example 全部不需要真套接字。假的 `Net` 是**脚本化的传输层**
（设计稿 §4），确定性来自两条硬规则：

- `net_accept` 从队列头取，**队列空了返回 `Err(NetError.Closed)`** —— 这就是服务器循环的
  确定性终止条件；
- `net_listen` 在假网络上总是成功，`port == 0` 时记下的端口**固定是 40000**（可重放）。

`serve_once` 把**发出去的响应**作为返回值（假网络没有「读回来看看」的口），所以 example 能把
它钉成常量：`serve_once(fake_net(), fake_net_connection("GET /health …")) => Ok("HTTP/1.1 200 OK…")`。
句柄在函数里 `let` 出来、`net_close` 掉，没有一个 example 需要真端口或真时钟。

### ③ 地址与端口的可见性

`Net` 是**粗能力**（ROADMAP §10 第 5 条「少而粗」）：拿到它就等于拿到全部 IPv4 TCP，
语言层不限制地址。所以标准③落在**程序自己**，本包能证明的是：

1. `main` 的签名只有 `Console` / `Net` / `args`，没有第二个网络入口；
2. `examples/net-http.ths` 头两行是 `const HOST = "127.0.0.1"` / `const PORT = 8080`，
   `main` 里只有**一处** `net_listen(net, HOST, port)`；`port` 可被 `args[0]` 覆盖（`0` = 内核挑）；
3. 服务端往外连的调用点**不存在**（`net_connect` 只在 `tests/net.cpp` 里被用到，那是测试不是例子）；
4. 端口在**跑起来之后**仍然可见：程序先 `println` 一行 `listening 127.0.0.1:<port>`，再阻塞在
   `accept` 上。`net_http` 对这个字符串做断言——**不是**从管道里读端口来当输入，
   而是反过来验证「它打印的就是它监听的那个」。

`--once` 只给集成测试用：处理完一条连接就返回，`ctest` 才有一个确定的结束时刻。

## 3. 真套接字回环测试的内容（`tests/net.cpp`）

五组，全部只碰 `127.0.0.1`，端口由内核挑（`port = 0` + `net_local_port`），**不连外网**：

| 组 | 断言什么 |
|---|---|
| `fake_network_is_scripted` | `fake_net_incoming` 返回同一个句柄；`recv` 按 `max_bytes` 切片（`GET /` → ` HTTP/1.` → `1\r\n\r\n`）；读尽是 `Ok(b"")` 而非 `Err`；空队列 `accept` 报 `Closed`；假 `send` 返回长度；关闭幂等、关掉再写报 `InvalidHandle`；假 `connect` 立刻 EOF；假 `listen` 的端口固定 40000 |
| `invalid_handles_and_bad_arguments` | 五个原语对 `null` 句柄报 `InvalidHandle` 而不是崩；监听句柄不能 `send`/`recv`、连接句柄不能 `accept`/`local_port`；`recv(0)` 与 `recv(-3)` 报 `RecvFailed`（参数错误，不是 EOF） |
| `failures_are_classified` | 连一个探过又放掉的端口 → `ConnectFailed`；`no-such-host.invalid` → `ResolveFailed`（连和监听两条路）；端口 70000 → `ResolveFailed` 或 `ConnectFailed`，**不静默连到 4464** |
| `loopback_round_trip` | 真 `listen` → 客户端线程 `connect` → 服务端 `accept`；客户端**分两段写**同一个请求，服务端要拼成一个完整请求（钉住「一次 recv 不等于一段」）；服务端 `send` 返回整段字节数；关掉的真连接再写报 `InvalidHandle`；客户端逐字节收到响应 |
| `thesis_server_serves_http`（只给 `net_http`） | 探一个回环端口交给 `thesis run examples/net-http.ths <port> --once`；60 s 内起监听（JIT 首次编译要几秒）、发一个真 `GET /`、断言响应与 example 的期望**逐字节相同**、进程退出码 0、stdout 里有 `listening 127.0.0.1:<port>` 与 `served …` |

两个防挂死的细节：`recv` 都设了 `SO_RCVTIMEO`（`thesis_net_set_recv_timeout_ms`，**语言层没有
这个入口**，只有测试用），所以对端不说话时测试自己回来，不靠 ctest 的全局超时兜底；
`net_tests` 不做清理线程，句柄在进程退出时随 arena 一起放掉。

## 4. 实测数字

构建（前台，MSVC 18 Build Tools + 仓库内 LLVM 23.1.5，Ninja 2 路并行）：

```text
cd cpp && export LLVM_ROOT="F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc"
export CMAKE_BUILD_PARALLEL_LEVEL=2 && cmd //c build.cmd
→ 181/181 目标，含新目标 net_tests（链 ws2_32，由 thesis_collections 的 PUBLIC 依赖带给所有可执行文件）
```

| 项 | 结果 |
|---|---|
| `ctest` | **39/39 通过**（基线 37 + `net_runtime` + `net_http`）。全量 185 s（冷跑 341 s），`net_runtime` 4.12 s、`net_http` 4.65 s |
| `thesis test examples` | **1049 条通过**（基线 1025 + `examples/net-http.ths` 的 24） |
| `thesis test --leak-check examples/net-http.ths` | **24 个例子，0 个不平衡** |
| 诊断 golden | **4 条新快照**（`T0462` ×1、`T0475` ×3），`golden` 目标全绿（`diagnostics.golden.json`） |
| `reserved_words` | 内建类型名 **18**（+`Listener` / `Connection`）、能力名 7（`Net` 从占位变成可用） |

**一个要说明的偏差**：任务交接时预计「37 + 1 = 38」，实际是 **39**——`net_tests` 一个可执行
文件在 `CMakeLists.txt` 里注册了**两个** ctest 条目（`net_runtime` 不带参数、`net_http` 把
`thesis.exe` 传进去跑真程序用例）。多出来的那一条不是新测试文件，是同一个二进制的第二种调用方式；
拆成两条是为了让「运行时契约」和「真起一个 thesis 进程」各有一个独立的超时（120 s / 180 s）。

### 收尾时补的一处真实缺口（5.4 的覆盖门）

第一次全量 `ctest` 时 **`stdlib_docs` 红**，22 条失败，全部是 6.2 新增的十一个内建名
既没有正文也没有排除理由：5.4 的覆盖门要求「编译器认识的每个名字要么有正文、要么在排除表里
带理由」，而 6.2 只加了名字没加文档。修法不是放宽门，是**把文档补齐**：

- `docs/stdlib/builtins.json` 加 **7 条正文**（七个 `net_*`，`capability: "Net"`，example 用
  `fake_net()` / `fake_net_listener` / `fake_net_connection`）+ **4 条排除**（四个假构造器，
  理由与 `fake_fs` / `fake_process` 同一条）；
- 返回句柄的条目在页面上写成 `Ok(<Listener>)` / `Ok(<Connection>)`，`net_recv` 写 `Ok(<Bytes>)`——
  句柄不能打印（`T0475`）、`Bytes` 没有字面量语法，那一格只是类型上的样子，具体断言由条目的
  `probe` 把 `Result` 折成可打印的值完成（`net_recv` 折成 `Result<Text, TextError>`，
  `net_local_port` / `net_send` 直接是 `Result<Int, NetError>`，可打印）；
- 覆盖门与生成器的能力表从五种补到**六种**（加 `Net` → 参数名 `net`、默认假 `fake_net()`），
  这不是放宽断言：门仍然要求「每个名字有正文或理由」「example 全部过 check 与 test」，
  只是把 6.2 的第六个能力纳入同一套规则；
- `python tools/gen_stdlib_docs.py` 重新生成 `builtins.md`（`--check` 逐字节一致）。

补完之后的实测：**编译器名单 117 个 = 正文 98 条 + 排除 19 条，113 条 example 过 `check` 与 `test`**。
ROADMAP / STATUS / PHASE-5.4 里的 `106 = 91 + 15` 是 5.4 交付当时的快照，**现在已陈旧**——
这三处的刷新留给主线落账（§6 列为遗留）。

## 5. 不做的三件事与理由

| 不做 | 裁定与理由 | 阻塞点 |
|---|---|---|
| **TLS** | **已补（2026-11-19）**，用 Windows 自带的 SChannel（`secur32` + `crypt32`），不动 `Net` 的能力形状，`https://` 由 `http_get` 在连接后握手；信任根用系统根存储。与 `net.cpp` 一样，只有 Windows 有真实现，其他平台返回 `Unsupported`。**TLS 服务端仍未做**。[补交验收](PHASE-6.2-TLS.md) | 当时的三处阻塞点没有全部消失：`Net` 不拆（`https` 的「加密了吗」落在 URL 上）、信任根退到系统存储、测试向量改成真主机 + badssl 的负例 |
| **HTTP/2** | **不做**。需要连接复用 + 多路复用 + 帧层状态机；语言里没有锁，多路复用只能用任务加通道 | 6.1 的 `spawn` / 取消还没落地，6.3 的连接抽象也还没 |
| **连接池** | **不做**，而且 6.2 有意**不缓存**：每个连接 `let` 一个、`net_close` 一个。语言里没有「池对象」，池只能是一个长命任务持有它、别的任务通过通道请求 | 同上（`spawn` / `channel`），6.3 的十万连接要靠句柄池 |

另外三条**如实记下的边界**（不是「以后再说」，是本包的形状决定的）：

- **阻塞 IO 不可取消、不可设超时**：`net_accept` / `net_recv` 一旦阻塞就等到底。`NetError.Cancelled`
  现在就把位置占住（每一个可能阻塞的错误枚举都要有「不做了」），但真行为等 6.1 的取消 API。
  例子里的服务器因此是**单线程、一次一条连接**——这正是 6.3 要改的东西。
- **别的平台没有真路径**：`runtime/net.cpp` 的真套接字只有 `_WIN32` 分支；其他平台返回
  `Err(NetError.BindFailed)` 之类的失败，保证能编、例子照样跑（假 `Net` 与平台无关）。
  「仅 Windows」是 6.6（交叉编译）要消掉的边界。
- **句柄的宿主结构不单独回收**：`net_close` 立刻 `closesocket`（**fd 不泄漏**），但那块约 40 字节的
  arena 结构留到进程退出。修法是 6.1 的资源登记表（作用域出口统一回收），不是 6.2。

## 6. 遗留风险

1. **非 Windows 未实跑**：BSD sockets 分支写好了但本机没有 Linux/macOS，也没有 runner。
   `net_runtime` / `net_http` 在那两个平台上**没有证据**。
2. **`net_http` 有一个探端口窗口**：测试先 `listen(port=0)` 读出端口再放掉，然后把端口交给
   `thesis run` 去绑。窗口是「放掉之后、它 bind 之前」，同期没有别人用这个端口，实践中稳定，
   但理论上可被抢占（抢了就红，不会静默通过）。
3. **`net_http` 依赖 JIT 首次编译时间**：连接重试给了 60 s 窗口（300 次 × 200 ms），ctest 的
   TIMEOUT 是 180 s。机器极慢时这是先炸的地方。
4. **句柄 arena 泄漏按连接计**：一个长跑的服务器会累积约 40 字节/连接直到进程退出。
   6.2 的例子是 `--once`，所以实测里看不到；这条**不是**「没有泄漏」，是「泄漏的东西是
   显式关闭后剩下的宿主结构」。
5. **`T0475` 与 6.1 共用**：任务/通道句柄到时候用同一条码，诊断文案要能同时说清两类句柄。
   合并由主线处理，本包只落 `Listener` / `Connection` 的文案与四个反例。
6. **文档口径待主线落账**：ROADMAP 6.2 行、`specs/STATUS.md` 的 6.2 行仍是开工前的状态；
   ROADMAP / STATUS / PHASE-5.4 里「106 个内建名 = 91 + 15」在补完 7 条正文后应为
   **117 = 98 + 19**（本页 §4 是实测值）。
7. **粗能力没有授权粒度**：`Net` 不区主机/端口。细粒度授权（`thesis audit` 列出每个依赖用到的
   能力）是阶段 5 的供应链话题，不是 6.2——所以「能连哪些主机」只能靠读程序，不能靠编译器拦。

## 7. 复现命令

```bash
cd cpp
export LLVM_ROOT="F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc"
export CMAKE_BUILD_PARALLEL_LEVEL=2
cmd //c build.cmd                       # 必须前台：后台会丢 MSVC 的 INCLUDE

"/e/Microsoft Visual Studio/18/BuildTools/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/ctest.exe" \
  --test-dir build --output-on-failure

cd ..
./cpp/build/bin/thesis.exe test examples
./cpp/build/bin/thesis.exe test --leak-check examples/net-http.ths
python tools/gen_stdlib_docs.py --check
```

`docs_blocks` 用固定的 `%TEMP%\thesis-docs-blocks`：多个 worktree 同时跑全量 `ctest` 时，
它可能与另一个进程抢同一个临时目录（表现是批量「读不了 blockN.ths」）。单跑一次
`ctest -R docs_blocks` 复验即可，那不是回归。
