# 6.2 网络：设计稿

> 后续实现说明：2026-11-20 的 [service-transport-design.md](service-transport-design.md)
> 已替换本稿的进程级 arena 保留边界：语言网络句柄采用 token + 在途 lease，
> `net_close` 删除登记，编译器生成求值/绑定作用域清理；默认等待为 Windows IOCP、
> Linux epoll、macOS kqueue。下文保留 6.2 原始工作包的接口与历史裁决。

> 状态：**设计稿先于实现**。范围是「把 `Net` 从占位能力名变成能干活的阻塞 TCP」，
> 外加一个能跑通的最小 HTTP/1.1 服务端。TLS、HTTP/2、连接池**不实现**，只写清阻塞点（§8）。
>
> 本稿是 6.2 的协调契约：实现按这里落地，验收记录见
> [verifications/PHASE-6.2.md](verifications/PHASE-6.2.md)。写法照
> [capability-design.md](capability-design.md) 与 [io-design.md](io-design.md)：
> 要解决的问题 → 形状与规则 → 不做什么 → 测试标准。

## 0. 范围与 ROADMAP 标准

ROADMAP-DETAIL §6.2 的三条：

| 标准 | 怎么落 |
|---|---|
| ① HTTP/1.1 的一致性用例 | `examples/net-http.ths` 的**纯函数** `http_respond(request)` 用 example 钉住请求行/头解析与响应构造；真套接字跑同一份解析（`tests/net.cpp` 断言响应与 example 的期望逐字节相同） |
| ② example 用假的 `Net` | `fake_net()` + `fake_net_incoming` / `fake_net_listener` / `fake_net_connection`；`serve_once` 的 example 走完整 accept → recv → send → close |
| ③ 能连哪些主机、监听哪个端口从 `main` 的签名和调用点列出来 | 见 §6：`Net` 是粗能力，语言层不限制地址；例子把地址写成顶层 `const`，`main` 里只有一处 `net_listen` |

「TLS 用现成的库并通过它的测试向量」这条**做不到**：本机没有 TLS 库，引入第三方依赖
不在本包范围（§8 记下裁定的理由）。TLS 是**阶段 5 供应链 / 4.5 标准库第二层**的候选，
不是 6.2 的交付。如实记录：**TLS 未实现**。

## 0.1 与 [concurrency-syntax-design.md](concurrency-syntax-design.md) 的两处冲突裁定

照 capability-design §7 的先例，把开工后撞到的内部矛盾先裁定掉：

**裁定一：`T0464` 已经被 `ForeignFirstParam` 占用，句柄逃逸用新码 `T0475`。**
concurrency-syntax-design §1.5 的码表是在 4.1 之前写的；4.1 的 `extern fn` 落地时
`T0464`–`T0467` 分给了 `Foreign` 的四条诊断。诊断码是**先到先得**的一张表
（`cpp/src/thesis/codes.h` 是唯一来源），所以本包给「资源/句柄逃逸」开新码
`T0475 ResourceEscapes`，语义与那份设计稿的规则十完全一致。6.1 的任务/通道句柄
到时候共用这条码（理由相同：寿命必须等于创建它的函数），不再另立。

**裁定二：`Net` 能力的粒度不变，句柄是新的一类类型。**
concurrency-syntax-design 把 `Task` / `Channel` 定为「资源」；6.2 的 `Listener` / `Connection`
是同一类东西。但本包**不**实现 `Task` / `Channel`，也不动它们的类型位置。

## 1. 两种内建资源：`Listener` / `Connection`

网络句柄是**资源**，不是值、不是能力、不是集合。

| 名字 | 是什么 | 运行期 |
|---|---|---|
| `Listener` | 一个已 `bind` + `listen` 的套接字 | 一个 `ptr`，指向运行期句柄 |
| `Connection` | 一个已连接（服务端 `accept` / 客户端 `connect`）的套接字 | 同上 |

它们和 6.1 的 `Task` / `Channel` 同属「资源」这一类（concurrency-syntax-design 规则十），
能出现的位置只有三个：**`let` 绑定 / 形参的最外层类型 / 作为实参往下传**（外加 `match`
把 `net_*` 的 `Result` 拆开时的绑定）。其余一律 `T0475 ResourceEscapes`：

- 不能作为**返回值**（包括 `Result` 的成功负载、`Option<Listener>` 的负载）；
- 不能进 `List` / `Map` / `Set`，不能当枚举字段；
- 不能被闭包捕获，也不能出现在闭包的形参/返回类型里；
- 不能 `==` 比较（报 `T0415 BinaryNotApplicable`）、不能打印（报 `T0475`）、不能当 `Map` 的键；
- 不能出现在顶层 `const`。

为什么可以写成**形参**：`fn serve_once(net: Net, listener: Listener) -> …` 是「在拿到的这个句柄上用」
的正写法。不允许它当形参，服务器循环就只能挤在 `main` 里，读的人反而看不出边界。
形参是最靠近授权来源的位置——和能力的理由一模一样（capability-design §2 规则二）。

为什么**不能**作为返回值：能力已经踩过这条路。返回值让读者在调用点看不出这个值从哪来、
什么时候关；句柄更糟，它背后是 OS 资源，寿命必须等于一个函数。

### 1.1 类型层落地

`Ty::Kind::Resource`，`enumName` 记 `Listener` / `Connection`：

| 位置 | 行为 |
|---|---|
| ABI | `ptr`（和 `Capability` 一样一个机器字） |
| 引用计数 | **不参与**（`needsRc == false`）：句柄的释放是显式的 `net_close`，不是降计数 |
| 相等 / 打印 / 常量折叠 | 全部拒绝（类型层就报错，运行期没有这些入口） |
| 形参 | 允许（最外层）；`List<Listener>` 之类的嵌套由逃逸检查拒掉 |
| 返回 | `T0475`（递归查 `Result` / `Option` / `List` / 枚举字段 / 闭包签名） |
| 闭包捕获 | `T0475` |
| `let` 绑定 / 实参 / `match` 绑定 | 允许 |

`Listener` / `Connection` 是**内建类型名**（`builtinTypeNames()`），因为它们要能写在形参位置上。
用户不能把它们声明成字段类型，所以「句柄进集合」只有 `[conn]`、`List<Listener>` 这两种
又写得出来又推得出的形状——它们都在 `validateCollectionType` 的嵌套检查里被拒。

### 1.2 谁分配、谁释放

- 句柄只由 `net_listen` / `net_accept` / `net_connect` 三个内建**在调用点**造出来，
  以及四个 `fake_net_*` 假构造器（§4）。语言里没有第二个来源。
- `net_close(net, handle)` 是唯一的释放口，**幂等**：关一个已经关掉的句柄是空操作。
- 运行期把句柄分配在一块**进程级 arena** 上（`runtime/net.cpp` 的 `g_handles`），
  单个句柄的存储不单独回收，进程退出时一起释放。为什么接受这个「每连接几十字节」的泄漏：
  语言没有析构（LANGUAGE.md §4.3），句柄的寿命是 `let` 的作用域，而发射器没有
  「作用域出口遍历所有句柄」的登记表——那要 6.1 的资源登记先落地。**这是 6.2 的已知边界**，
  记在验收记录里；6.3 的「10 万个空闲连接 ≤ 16 KB/连接」要靠句柄池 + 显式回收，不是这里的形状。
  `net_close` 立刻 `closesocket`，所以**文件描述符**不会泄漏，泄漏的只有那块 40 字节的宿主结构。

## 2. 内建函数

全部是 `Net` 能力下的 I/O 内建（`T0462` 管纯度：纯函数里调它们直接报错）。
运行期原语在 `runtime/net.cpp`，`ws2_32` 由宿主与 `thesis build` 的链接命令带上。

```thesis-sketch
net_listen(net: Net, host: Text, port: Int) -> Result<Listener, NetError>
net_local_port(net: Net, listener: Listener) -> Result<Int, NetError>
net_accept(net: Net, listener: Listener) -> Result<Connection, NetError>
net_connect(net: Net, host: Text, port: Int) -> Result<Connection, NetError>
net_send(net: Net, conn: Connection, bytes: Bytes) -> Result<Int, NetError>
net_recv(net: Net, conn: Connection, max_bytes: Int) -> Result<Bytes, NetError>
net_close(net: Net, handle: Listener) -> Unit       # 也接受 Connection
```

`net_close` 的第二个形参是「`Listener` 或 `Connection`」：两个内建资源类型共用同一个关闭原语，
类型检查器接受两者之一（别的类型报 `T0414`）。`net_close` **不返回 `Result`**——关闭已经关闭的句柄
是空操作，而「关不掉」只发生在操作系统层面（这时进程也快没了）。它照 `fs_exists -> Bool` 的先例，
不为一个不会改变程序决策的失败开一个错误支。

### 2.1 语义细节

| 函数 | 语义 |
|---|---|
| `net_listen` | 只做 IPv4 TCP。`host` 为空串或 `0.0.0.0` 表示所有网卡；`port == 0` 让内核挑一个临时端口，用 `net_local_port` 读回来。`SO_REUSEADDR` 打开，`listen` 的 backlog 用 `SOMAXCONN` |
| `net_accept` | **阻塞**，直到有连接或出错。返回的 `Connection` 由调用者 `net_close` |
| `net_connect` | **阻塞**，直到连上或失败。`host` 走 `getaddrinfo`（IPv4、`SOCK_STREAM`） |
| `net_send` | 阻塞地把 `bytes` 全部写完，返回写的字节数（等于 `thesis_bytes_length(bytes)`） |
| `net_recv` | 阻塞地读最多 `max_bytes` 字节。**读到 0 字节不是错误**：返回 `Ok(b"")`，那是对端关了写端（EOF）。`max_bytes <= 0` 返回 `Err(NetError.RecvFailed)` |
| `net_close` | 幂等；对已关闭的句柄是空操作 |
| `net_local_port` | 监听套接字 `bind` 之后的真实端口（`port == 0` 时唯一能知道它的办法） |

**为什么 `recv` 的空串是 `Ok` 而不是 `Err(Closed)`**：EOF 是正常的对话结束，服务器要先把手里
已经收到的东西处理完；把它做成错误会让每个读循环多一条专门处理「干净结束」的分支。

## 3. `NetError`

```thesis
enum NetError
  BindFailed
  ConnectFailed
  ResolveFailed
  AcceptFailed
  SendFailed
  RecvFailed
  Closed
  InvalidHandle
  PermissionDenied
  Cancelled
```

- 变体**不带字段**（6.2 的边界）：原因由函数名 + 变体说清，地址不进错误值。带字段的变体
  （`BindFailed(host, port)`）留到 6.5 的可观测（日志/指标要机器可读的现场）。
- `Cancelled` 现在就占住（concurrency-syntax-design 规则十三：每一个可能阻塞在能力调用上的
  错误枚举都必须有「不做了」）。阻塞的 `accept` / `recv` 在 6.1 的取消 API 落地后从这里返回；
  **6.2 的阻塞 IO 不可取消**（§8）。
- 运行期只回报**原因码**（0–9，顺序与变体一致；`-1` = 成功），`Result` 与枚举的布局仍归发射器
  （和 `IoError` 同一条约定，见 `runtime/capability.h` 的文件头）。
- `NetError` 和 `IoError` 一样**按需注入**：解析层扫 token，见到 `NetError` 或任何一个 `net_*` /
  `fake_net*` 名字才合成声明。理由照抄 capability-design §7.4——无条件注入会让每个模块都导出一个
  同名的枚举，而且 `Program::decls` 就不再是「源文件里写了什么」的忠实记录。

## 4. 假 `Net`

```thesis-sketch
fake_net() -> Net
fake_net_incoming(net: Net, request: Text) -> Net            # 往假网络里排一条“进来的连接”，返回同一个句柄
fake_net_listener(port: Int) -> Listener                     # 假监听句柄（net_accept 只认它的存在）
fake_net_connection(request: Text) -> Connection             # 假连接：带一段待读的请求字节
```

假的 `Net` 是**脚本化的传输层**，不是真套接字：

- `fake_net_incoming(net, "GET / HTTP/1.1\r\n…")` 把一段请求字节排进队列，当成一个已经
  `accept` 好的连接；`fake_net_listener(0)` 造一个监听句柄；`net_accept` 从队列头取一条，
  **队列空了返回 `Err(NetError.Closed)`** —— 这就是服务器循环的确定性终止条件。
- `fake_net_connection("GET / …")` 单独造一条已连接句柄：`net_recv` 把排着的字节按 `max_bytes`
  吐出来，吐完再读返回 `Ok(b"")`（EOF）。它不依赖某个具体的 `fake_net()` 句柄，所以
  `serve_once(fake_net(), fake_net_connection(req))` 只写一次 `fake_net()`。
- `net_listen` 在假网络上总是成功；`port == 0` 时记下的端口**固定是 40000**（可重放：
  同一个 example 每次都是同一个数，不依赖调用顺序）。
- `net_send` 记下写了多少字节并返回长度（假的网络没有对端，写不会失败）。
- `net_connect` 在假网络上造一个空连接（`recv` 立刻 EOF）。

**它仍然只是输入**（capability-design §5）：example 通过函数的**返回值**判断对错，
没有「看假网络里现在有什么」的读口。`serve_once` 因此把**发出去的响应**作为返回值，
example 才能把它钉成常量。

## 5. 最小 HTTP/1.1 服务端

`examples/net-http.ths`，两段，边界清楚：

```thesis-sketch
fn http_respond(request: Text) -> Text                          # 纯函数：请求 → 响应（可 example）
fn serve_once(net: Net, conn: Connection) -> Result<Text, NetError>  # recv → http_respond → send → close
```

- **支持**：`GET /`（`200 OK` + 固定正文）、`GET /health`（`200 OK` + `ok\n`）、
  未知路径（`404 Not Found`）、未知方法或坏请求行（`400 Bad Request`）、空请求（`400`）。
  响应一律带 `Content-Type` / `Content-Length` / `Connection: close`，写完就关连接。
- **不支持**：请求体、分块传输、keep-alive、管线化、HTTP/2、TLS。都写在 §8。
- 读循环：`recv` 累加到 `\r\n\r\n` 或 EOF 为止，再交给纯函数。累加在 `Text` 上做
  （`text_from_bytes` 之后按 `text_contains(acc, "\r\n\r\n")` 判断），因为 header 必然是合法 UTF-8。
  循环上限 64 KiB（防止一个不关写端的对端把内存吃光），超了按 `400` 回。
- `main(out: Console, net: Net, args: List<Text>) -> Result<Unit, NetError>`：
  `const HOST = "127.0.0.1"`、`const PORT = 8080`；`args` 里第一个参数可以覆盖端口（`0` 表示内核挑），
  `--once` 处理完一条连接就返回，**只给集成测试用**。`net_local_port` 的结果用 `println` 打出来，
  测试据此连上去。

为什么把解析写成纯函数：标准①要的是「一致性用例」，而纯函数的 example 就是用例本身——
同一个 `http_respond` 在假网络、真网络、以及 `tests/net.cpp` 的真套接字里跑的是同一份代码。

## 6. 能力边界：能连哪些主机、监听哪个端口

`Net` 是一个**粗能力**（ROADMAP §10 第 5 条「少而粗」）：拿到它就等于拿到全部 IPv4 TCP。
语言不限制地址——那需要一个比 `Net` 细的能力系统（按 host/port 的授权），而 6.2 不做这种事。

所以标准③落在**程序自己**：本包里能证明的是

1. `main` 的签名里只有 `Net`（外加 `Console` / `args`），没有别的网络入口；
2. `main` 的调用点里只有一处 `net_listen(net, HOST, PORT)`，`HOST` / `PORT` 是顶层 `const`，
   读 `examples/net-http.ths` 的头两行就能列出来；
3. 客户端方向的 `net_connect` 在例子程序里**没有调用点**——服务端例子不往外连，
   这本身就是可列出的结论（它在 `tests/net.cpp` 里被用到，那是测试不是例子）。

这不是「语言禁止连别的主机」，而是「读这个程序的人能把它连的主机列出来」。区别写在这里，
因为 ROADMAP 的措辞容易被读成前者。细粒度授权（`Net("example.com", 443)` 这类）是阶段 5 的
供应链话题（`thesis audit` 列出每个依赖用到的能力），不是 6.2。

## 7. 诊断

| 码 | 名字 | 触发 | 正例 / 反例 |
|---|---|---|---|
| `T0475` | `ResourceEscapes` | `Listener` / `Connection` 出现在返回类型（含 `Result` 负载）、容器元素、枚举字段、闭包签名或闭包捕获 | 正：`fn serve_once(net: Net, conn: Connection) -> …`；反：`fixtures/err-net-resource-return.ths` |
| `T0475` | 同上 | `let xs = [conn]` / `List<Listener>` 形参 / 打印句柄 | 反：`fixtures/err-net-resource-container.ths` |
| `T0475` | 同上 | 闭包捕获 `conn` | 反：`fixtures/err-net-resource-closure.ths` |
| `T0462` | `ImpureCall` | 纯函数里调 `net_*` | 反：`fixtures/err-net-impure.ths` |
| `T0415` | `BinaryNotApplicable` | `conn1 == conn2`（句柄暴露身份） | 由既有的结构比较检查覆盖（`incomparable` 加一条 `Resource` 分支） |
| `T0414` | `ArgTypeMismatch` | `net_listen` 的 `port` 不是 `Int`、`net_send` 的负载不是 `Bytes` 等 | 由既有参数检查覆盖 |

`T0475` 的文案与 6.1 的任务/通道句柄共用一条码（见 §0.1 裁定一）。

## 8. 不实现的东西与阻塞点

**TLS。** 本机没有 TLS 库，引一个第三方依赖会破坏「零依赖」这条线（ROADMAP §10）。
阻塞点有三处，按顺序：

1. `Net` 能力要不要拆成 `Net` / `Tls`？拆了是第二个能力（签名变长），不拆则「加密了吗」看不出来。
   倾向**不拆**：`net_listen` / `net_connect` 加一个 `tls: Bool` 参数会把「安全」变成运行时开关，
   更糟；正确形状是让 `Connection` 有个加密变体，但那要 6.3 的连接抽象先落地。
2. 证书与信任根放哪：语言里没有全局状态，信任根只能作为 `main` 的一个能力实参（`TrustStore`）。
   这是**第八个能力**，要过 ROADMAP §4 两问。
3. 测试向量：TLS 库的标准向量（RFC 8448 之类）要求确定性随机源；`Clock` 有归属了，
   随机数还没有能力归属。

**HTTP/2。** 需要连接复用 + 多路复用 + 帧层状态机。语言里没有锁，多路复用只能用任务
（6.1 的 `spawn`）加通道（6.3 的十万连接）。阻塞点：6.1 的取消还没落地。

**连接池。** concurrency-syntax-design §1.4 已经裁定：语言里没有「池对象」，池只能是
**一个长命任务持有它**，别的任务通过通道请求它。阻塞点：`spawn` / `channel`。
6.2 的每个连接都是 `let` 一个、`net_close` 一个，故意不缓存。

**阻塞 IO 不可取消、不可设超时。** `net_accept` / `net_recv` 一旦阻塞就等到底；
超时只能靠 6.1 的取消（`Cancelled`）或 `Clock` 的 `join_until`，两者都不在本分支。
例子里的服务器因此是**单线程、一次一条连接**：这正是 6.3 要改的东西。

**别的平台。** `runtime/net.cpp` 的真套接字只有 `_WIN32` 分支（Winsock2 + `ws2_32`）。
其他平台的真路径返回 `Err(NetError.BindFailed)` 之类的失败，保证代码能编、例子仍然可跑
（假 `Net` 与平台无关）。「仅 Windows」是 6.6（交叉编译）要消掉的边界。

**DNS。** 用 `getaddrinfo`（IPv4、`SOCK_STREAM`）。它阻塞、不可取消，和上面一条同源。

**句柄存储不单独回收。** 见 §1.2：`net_close` 关掉套接字，那块 40 字节的宿主结构留在 arena 里
到进程退出。修法是 6.1 的资源登记表（作用域出口统一回收），不是 6.2。

## 9. 测试

| 层 | 在哪 | 断言 |
|---|---|---|
| 纯函数一致性 | `examples/net-http.ths` 的 example | `GET /` → `200`、`GET /health` → `ok`、未知路径 → `404`、坏请求行 → `400`、空请求 → `400`，逐字节 |
| 假 `Net` 的端到端 | 同上，`serve_once(fake_net(), fake_net_connection(req))` | 返回的响应文本与 `http_respond` 一致；fake 队列空时 `net_accept` 给 `Err(NetError.Closed)` |
| 真套接字（运行时） | `tests/net.cpp` 的 `net_runtime_loopback` | 同进程 `listen`/`connect`/`accept`/`send`/`recv`/`close`；`SO_RCVTIMEO` 兜底，不会永久挂住 |
| 真套接字（thesis 程序） | `tests/net.cpp` 的 `net_http_thesis_server` | 起 `thesis run examples/net-http.ths --once <port>`，连上去发 `GET /`，读到 `200` 与固定正文；ctest 60 s 超时 |
| 诊断 | `fixtures/err-net-*.ths` + golden | `T0475` ×3、`T0462` ×1 |
| 回归 | `ctest`、`thesis test examples` | 例子的条数只增不减（1025 → 更多）；golden 加四条快照 |

不在 CI 里连外网：所有真套接字都只碰 `127.0.0.1`，端口由 `port = 0` 让内核挑。
