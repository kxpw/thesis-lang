# 6.2 TLS 客户端传输层：设计稿

> 状态：**已实现（Windows / SChannel）**，语言层尚未接入（见 §4）。
> 本稿补的是 [net-design.md](net-design.md) §8 与
> [verifications/PHASE-6.2.md](verifications/PHASE-6.2.md) §5 里明确记下的
> 未完成项「TLS」。写法同那两份：要解决的问题 → 形状与规则 → 接入点 → 不做什么 → 测试。
>
> 验收记录：`cpp/tests/tls.cpp`（ctest 用例 `tls_runtime`）；实测见 §6。

## 0. 范围

交付的是**运行期的 C ABI**（`cpp/runtime/tls.h` / `tls.cpp`）：一条已建立的 TCP
连接上，把这层变成 TLS 1.2/1.3 客户端。**语言层没有新的内建名**，`https`
scheme 由下一步的 HTTP 客户端打开（§4）。

为什么不连语言层一起做：`specs/net-design.md` §8 的三个阻塞点里，第 1 条
（`Net` 要不要拆成 `Net` / `Tls`）和第 2 条（信任根放哪，是否第八个能力）
是**语言面**的裁定，不是运行期能替它决定的。运行期先把「能不能」变成
「能」，语言面就能单独把「怎么暴露」写清楚，两件事不互相卡住。这是 6.5
（观测）与 4.5（标准库第二层）同一个做法：先把原语接进运行期并注册给
JIT，再让发射层决定要不要用。

## 1. 为什么是 SChannel（而不是引一个 TLS 库）

**结论：用 Windows 自带的 SChannel（`secur32`）+ `crypt32`，零第三方依赖。**

四条理由，按重要性排：

1. **「零依赖」这条线是硬约束，不是偏好。** 仓库的构建只依赖 LLVM（编译器后端）
   与 Windows 系统库：`CMakeLists.txt` 原本只链 `ws2_32`，用户只需要装 VS Build
   Tools + LLVM 两个东西。引 openssl / mbedtls 会让「装什么才能编译这个仓库」
   从两项变成三项，并且要在 Windows 上处理它的构建系统、静态/动态链接、
   证书搜索路径 —— 收益只有「多一个已经装了的 TLS 实现」。ROADMAP §10 把
   这类「现在不定以后改不动」的事要求写下来，这一条就是写下来的结论。
2. **SChannel 是 OS API，和 `net.cpp` 的边界一致。** 6.2 的真套接字只有
   `_WIN32` 分支，其余平台返回失败但保证能编（net-design §8 最后一条）。
   TLS 走同一条边界：非 Windows 上 `runtime/tls.cpp` 的每个入口返回
   `Unsupported`，代码可编、测试走 SKIP。**这不是新增的边界，是把已有的边界
   延伸到新模块**；反过来，引第三方库会在非 Windows 上引入「本该能跑但现在
   没跑过」的新问题（PHASE-6.2 §6 遗留风险 1 已经记了这类风险）。
3. **信任根不用自己造。** 用系统 `ROOT` 存储意味着证书轮换、根过期、企业
   根注入（组策略）都由 OS 维护。自带信任根文件的做法要么落后于现实，要么
   逼用户手动更新仓库里的一个 `.pem`——两条都会在真机上悄悄出错。
4. **可测的失败分类。** SChannel 的错误码是稳定的 HRESULT 形状；配合
   `SCH_CRED_MANUAL_CRED_VALIDATION`（§2.2）我们能把「链不可信」和「主机名
   不符」分别确定地报出来，而不是靠字符串匹配错误消息。

**代价（如实记下）**：TLS 现在只有 Windows 实现。这与 6.2 的「仅 Windows」
是同一条边界，消掉它的工作是 6.6（交叉编译）/ 平台广度，不是这一项。

### 1.1 为什么不用 SChannel 的「把 socket 交给我」模式

SChannel 有两条路：让 `InitializeSecurityContext` 直接读写套接字，或者由调用方
自己在外面搬 `SECBUFFER_TOKEN`。这里选**后者**，理由有两条：

- 前者要求把 `SOCKET` 交出去，而 `net.cpp` 的句柄是**不透明指针**（`NetHandle`），
  交出去就得改 `net.cpp` 或加一个「取出 socket」的后门 —— 前者与「不要改
  `net.cpp`」冲突，后者会把一个本该封闭的类型打开。
- 后者让 TLS 完全不知道自己跑在什么套接字上：读是 `thesis_net_recv_raw`、
  写是 `thesis_net_send_raw`。将来 `net` 换成别的实现（比如 6.6 的 BSD
  sockets 分支），TLS 侧不用改一行。

代价是自己要处理「记录没读全」这件事：`SEC_E_INCOMPLETE_MESSAGE` 表示缓冲区
里是一条不完整的记录，SChannel **一个字节都没消费**，必须原样保留并继续读，
把整块重递（`tls.cpp` 的 `performHandshake` 里那处注释写的就是这条）。这是这条
路上唯一容易写错的地方，测试里的明文对端用例正好覆盖它。

## 2. 信任根与主机名校验

### 2.1 链：系统根 + SSL 策略

`certificateTrusted()` 两步：

1. `CertGetCertificateChain` 从系统 `ROOT` 建链，`RequestedUsage` 限
   `szOID_PKIX_KP_SERVER_AUTH`（**不**接受「只签代码/只签客户端」的证书）。
2. `CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, …)`，`dwAuthType =
   AUTHTYPE_SERVER`，`pwszServerName = 主机名`。

为什么一次策略调用而不是自己拼：`CERT_CHAIN_POLICY_SSL` 一个调用同时管四件事
—— 链到可信根、有效期、服务器用途 EKU、以及 `pwszServerName` 的**主机名匹配**
（含 SAN 优先、通配符、CN 兜底、IP 字面量的特例）。自己拼 `CertFindExtension`
至少要写四段，每一段都是「写错了不会报错、只会多接受一个坏证书」的地方。

### 2.2 为什么关掉 SChannel 自己的校验

`SCH_CRED_MANUAL_CRED_VALIDATION | ISC_REQ_MANUAL_CRED_VALIDATION` 让 SChannel
只做密码学（握手、记录层），**不判**证书。理由：

- 要判就必须知道「判的结果是什么」，否则「拒绝」和「为什么拒绝」只能在错误码
  里猜。自己判 = 分类是我们写的（§3 的映射表），不是反推出来的。
- `thesis_tls_peer_subject` 要用证书原文。SChannel 自动校验模式下证书仍然拿得到
  （`SECPKG_ATTR_REMOTE_CERT_CONTEXT`），但「校验失败时也该能看到是哪张证书」
  这件事在自动模式里更绕。

**这三条同时说明 `verify=1` 不是空转**：`self-signed.badssl.com`（自签）与
`wrong.host.badssl.com`（名字不符）都必须被拒，且都报 `CertificateInvalid`。
测试里的 `bad_certificates_are_rejected` 就是钉这个（§6 实测两行）。

### 2.3 `verify=0`：只给测试，语言层不暴露

`verify=0` 跳过 §2.1 的两步，握手照做。它存在的唯一理由是「对着明文端口 / 坏证书
端口验证失败分类」，也就是测试自己。**语言层不暴露这个开关**，理由和
net-design §8 第 1 条同源：把「安不安全」做成运行时 `Bool` 参数，等于让
程序在调用点就能把安全性关掉，而审计（`thesis audit` 的能力汇总）看不见这个
差别 —— 那正是 6.2 标准③想避免的形态。将来语言层要暴露的是「一个加密的
`Connection`」，不是「一个开关」。

对应地，测试里 `verify=0` **也**必须打不通明文对端（报文根本不是 TLS，
`SEC_E_ILLEGAL_MESSAGE`）：跳过证书校验 ≠ 跳过握手。

## 3. 错误映射

原因码（`*errorCode`，`-1` = 成功）与 `TlsError` 的变体顺序一致：

| 码 | 变体 | 什么时候 |
|---|---|---|
| 0 | `HandshakeFailed` | TCP 连不上/解析失败；版本不匹配；对端不是 TLS（明文 HTTP 端口、坏记录）；握手轮数超限；`ISC` 返回非证书类错误 |
| 1 | `CertificateInvalid` | 链不可信（自签、过期、非服务器用途 EKU、根不在系统存储）；主机名不符；`verify=1` 却拿不到证书；SChannel 报 `SEC_E_UNTRUSTED_ROOT` / `SEC_E_CERT_UNKNOWN` / `SEC_E_WRONG_PRINCIPAL` / `SEC_E_CERT_EXPIRED` |
| 2 | `SendFailed` | `EncryptMessage` 失败；底层 `net_send` 没写全；`len < 0`、`bytes == null && len > 0`、`len > 16 MiB` |
| 3 | `RecvFailed` | `DecryptMessage` 返回非 `OK`/非 `INCOMPLETE`/非 `CONTEXT_EXPIRED`；底层读失败；`max_bytes <= 0`；服务端发起重协商（§5） |
| 4 | `Closed` | 句柄为 null、已关闭、或握手没完成就用 |
| 5 | `Unsupported` | 非 Windows |
| 6 | `OutOfMemory` | `std::bad_alloc` |

三条备注：

- **没有 `ConnectFailed`。** `net.h` 有，但 TLS 侧不需要区分「连不上」和
  「握不上手」——对调用者来说都是「这条连接没建立」。少一个变体比多一个
  永远分不清的变体好；真要区分，先看 `net_connect`。
- **`SEC_E_ILLEGAL_MESSAGE` 归 `HandshakeFailed`，不归 `CertificateInvalid`。**
  它也是「证书链策略失败」的一个可能出口，但更常见的是「对端不是 TLS」。
  把它算成证书错误会让明文端口用例报出误导性的码，所以按「其余」处理；
  证书该拒的情况在 §2.1 就已经拒掉了，走不到这里。
- **`Closed` 与 EOF 不是一回事。** 对端发 `close_notify`（或 TCP FIN）是**读到
  0 字节** + `code == -1`，和 `net_recv` 的 `Ok(b"")` 约定一致（net-design §2.1）。
  `Closed` 只表示「这个句柄你不能再用了」。

## 4. 与 HTTP 客户端的接入点（下一步）

现在的形状（`cpp/runtime/tls.h`）：

```
void *thesis_tls_connect(const void *host, int64_t port, int64_t verify, int64_t *errorCode);
int64_t thesis_tls_send(void *conn, const void *bytes, int64_t len, int64_t *errorCode);
void *thesis_tls_recv(void *conn, int64_t maxBytes, int64_t *errorCode);   // Bytes*
void thesis_tls_close(void *conn);
const void *thesis_tls_peer_subject(void *conn);                          // 可选，Text*
```

`http_get` 接上 TLS 分四步：

1. **按 scheme 分流**。`https` 先按原样解析出 `host` / `port`（缺省 443），
   调 `thesis_tls_connect(host, port, 1, &code)`；`http` 继续走
   `thesis_net_connect_raw`。返回的句柄类型不同，所以 `http_get` 内部需要一个
   二元分支（或一个 `send`/`recv`/`close` 的函数指针结构）。
2. **替换读写两个原语**。`thesis_tls_send(conn, data, len, &code)` 与
   `thesis_net_send_raw(net, conn, bytes, &code)` 的参数口径不同：前者收**裸指针
   + 长度**，后者收 `Bytes*`。发射器在 `https` 分支里把 `Bytes` 拆成
   `thesis_bytes_data` / `thesis_bytes_length` 传进去，读回来的 `Bytes*` 两边一样，
   上层逻辑不用动。
3. **`close` 换成 `thesis_tls_close`**（它会先发 `close_notify` 再关 TCP）。
   `thesis_net_close_raw` 用在 TLS 句柄上是**未定义行为**：句柄是 `TlsConnection*`，
   不是 `NetHandle*`。这一点要用类型区分（`http_get` 的分支已经区分了）。
4. **AOT 链接行要补两个系统库**。`src/thesis/toolchain.cpp` 现在只给 Windows
   产物加 `-lws2_32`（net 用）。一旦有程序真的**引用** `thesis_tls_*`，链接会
   报 `undefined symbol: AcquireCredentialsHandleW` 等 14 个符号（实测）。
   补法是同一处加 `-lsecur32 -lcrypt32`。**本项没有改那一行**：语言层还没接，
   今天没有任何 AOT 产物引用这些符号（静态库按需拉取，`tls.cpp.obj` 不会被
   拉进来），所以现在加是无人使用的死配置。它和「发射器开始发
   `thesis_tls_*`」必须**在同一个提交里**落地，否则 AOT 产物链接失败。

另外两件**接入时必须一起定**的事（属于语言面，不在本项范围）：

- `TlsError` 要不要独立于 `NetError`，还是 `NetError` 加变体？与 net-design §8
  阻塞点 1 同一个问题。
- 信任根要不要成为第八个能力：接了 `https` 之后，`Net` 能力就等于「能对任意
  主机发起经认证的连接」，`thesis audit` 报出来的还是 `Net` 一个名字。

## 5. 已知缺口

按「会不会在真机上咬人」排序：

1. **只有 Windows。** 非 Windows 每个入口返回 `Unsupported`（§1 理由 2）。
   补法是 6.6 的平台广度（Linux 上对应 OpenSSL / rustls 之类的选择要另写裁定），
   不是在这里补。
2. **没有 RFC 8448 之类的确定性测试向量。** 那类向量要求能指定 client random /
   session id / 预主密钥；SChannel 不提供注入口，随机源也还没有能力归属
   （net-design §8 阻塞点 3）。所以现在的证据是**真握手 + 真 HTTP 200**
   （§6），不是逐字节的记录向量。这意味着「记录层的某个字节写错了」这类
   回归只能靠端到端用例发现，不能靠向量定位。
3. **没有 0-RTT / 会话恢复 / ALPN。** 0-RTT 有重放语义，需要语言层先有
   「幂等」这个概念；会话恢复要一个缓存（连接池同源问题，net-design §8）；
   ALPN 要 `SECBUFFER_APPLICATION_PROTOCOLS` —— HTTP/2 才有用处，而 HTTP/2
   本身未做。三者都不加，握手因此是「每次都完整」的，代价是每次连接多一个
   RTT。
4. **服务端发起的重协商报 `RecvFailed`。** TLS 1.2 的服务端可以在任意时刻
   重协商；SChannel 会返回 `SEC_I_RENEGOTIATE`。`tlsRecv` 现在按读失败处理，
   因为「重协商中途的证书要不要重验」是个策略问题（答案是「要」，但那意味着
   在数据路径里跑一遍 §2）。TLS 1.3 没有重协商，所以实践中很少撞到。
5. **客户端证书没有。** `SCH_CRED_NO_DEFAULT_CREDS` 明确禁掉；`ISC_REQ_MANUAL_
   CRED_VALIDATION` 下服务端要证书就是 `SEC_I_INCOMPLETE_CREDENTIALS` → 失败。
   mTLS 是阶段 5 供应链 / 服务间认证的话题。
6. **句柄的宿主结构不单独回收。** 和 `net.cpp` 同一条边界（net-design §1.2）：
   `thesis_tls_close` 会立刻释放 SChannel 上下文、凭据和 TCP 套接字（**不泄漏
   fd、不泄漏 SSPI 句柄**），但那块 `TlsConnection` 留在进程级 arena 到进程退出。
   一个长跑程序每建一条 TLS 连接会累积约 200 字节。修法是 6.1 的资源登记表。
7. **握手阶段有 30 s 的读超时，数据阶段没有。** 前者是兜底（不让一个不说话的
   对端把进程挂住），后者刻意恢复成无限等，与 `net` 的阻塞语义一致 ——
   「阻塞 IO 不可取消、不可设超时」这条边界没有因为 TLS 而改变
   （net-design §8）。`thesis_tls_set_recv_timeout_ms` 是测试接缝，语言层拿不到。
8. **`SO_RCVTIMEO` 到期报 `RecvFailed`，不报「超时」。** 原因同 `net`：
   错误枚举里没有 `Timeout`，加它等于承认「可以设超时」，而这件事要等 6.1 的
   取消。
9. **主机名只支持 ASCII。** `conn->target` 是逐字节展宽成 `wchar_t` 的，非 ASCII
   域名必须在调用侧先转 punycode。不这么做是因为「UTF-8 字符串 → 宽字符」要
   `MultiByteToWideChar`，而展宽错了的结果是**静默连到别的主机名**（SNI 与
   证书名匹配都错），比拒绝更糟。日文/中文域名在 `https` 接入时补。

## 6. 测试与实测

`cpp/tests/tls.cpp`（ctest：`tls_runtime`，`TIMEOUT 60`）四组：

| 组 | 断言 | 依赖外网 |
|---|---|---|
| `invalid_handles_and_bad_arguments` | null 句柄 → `Closed`；空主机名 / 端口 0 / 端口 70000 → `HandshakeFailed`；幂等关闭 | 否 |
| `plaintext_peer_is_not_a_tls_peer` | 本进程在 `127.0.0.1` 起明文端口，`verify=0` 也必须握手失败并报 `HandshakeFailed` | 否 |
| `bad_certificates_are_rejected` | `self-signed.badssl.com`、`wrong.host.badssl.com` 在 `verify=1` 下被拒，报 `CertificateInvalid` | 是 |
| `example_com_handshake` | `example.com:443` `verify=1` 完成握手；`peer_subject` 非空；手工发 `GET / HTTP/1.1`（`Connection: close`）后收到 `HTTP/1.1 200`；关闭后 `send`/`recv` 报 `Closed` | 是 |

另有一条**全程**的断言：四组跑完 `thesis_drain()` 之后，`thesis_live_objects()` 必须
回到基线。TLS 句柄的宿主结构留在 arena 里（§5 第 6 条），但每条用例造出来的
`Text` / `Bytes` 都要归零 —— 这是「句柄之外没有泄漏」的可测形式。

**离线不是红灯**：`THESIS_TLS_ONLINE=0`，或裸 TCP 都连不上目标时，打印 `SKIP`
并返回 0。跳过判据是「先探一次裸 TCP」（`tcpReachable`）而不是「TLS 失败就
跳过」—— 后者会把「TLS 实现坏了」也当成「没外网」，红灯永远亮不起来。
这是与 net-design §9「不在 CI 里连外网」的差异：那一条是回环用例的规矩，
TLS 没有回环对端可用（本机不跑 TLS 服务端），所以这一条是**允许连外网、
但连不上时跳过**。

实测（2026-11-19，Windows 11 + MSVC 18 BuildTools）：

```
对端证书 subject：example.com
响应首行：HTTP/1.1 200 OK
self-signed.badssl.com：拒绝（原因码 1）
wrong.host.badssl.com：拒绝（原因码 1）
6.2 TLS：运行时契约通过（跳过 0 组）
```

复现命令：

```powershell
cd cpp
$env:LLVM_ROOT='F:\thesis-lang\.llvm\clang+llvm-23.1.5-x86_64-pc-windows-msvc'
$env:CMAKE_BUILD_PARALLEL_LEVEL='2'
cmd /c build.cmd
& 'E:\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe' --test-dir build --output-on-failure
```

## 7. 不做什么（与本项无关，避免被读成「漏了」）

- **不改 `runtime/net.cpp`。** TLS 只借用它的四个原语（`connect_raw` /
  `send_raw` / `recv_raw` / `close_raw`）与两个测试接缝。理由见 §1.1。
- **不在语言层加内建名。** `net.h` 的七个原语、`examples/net-http.ths` 的 24 条
  example、诊断码表都不动 —— 语言面要不要暴露 TLS 是 §4 列出的两个待裁定问题。
- **不做服务端 TLS。** 6.2 只有客户端：语言层的 `net_listen` 一条连接一次
  服务，TLS 服务端要证书配置（私钥从哪来）与握手驱动，那是另一项。
- **不做证书固定（pinning）/ 自建信任根。** 信任根固定为系统存储（§2.1）。
  pinning 与「信任根作为能力实参」是同一个待裁定问题（net-design §8 阻塞点 2）。
