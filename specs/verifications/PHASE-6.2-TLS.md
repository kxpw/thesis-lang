# 工作包 6.2 的 TLS 与 `https` 客户端（补交）

状态：**完成（2026-11-19）**，范围是 **Windows SChannel 的 TLS 客户端 + `https`
接入**。TLS 服务端、HTTP/2、连接池仍不做，边界见 §3。

> 这份记录补的是 [PHASE-6.2.md](PHASE-6.2.md) §5 当时列为「不做」的 TLS。
> 当时的三个阻塞点（`Net` 拆不拆、信任根、确定性随机源）没有全部消失；
> 这里选择的是**不拆 `Net`、信任根用系统根存储、测试用真实主机 + 真实
> 错误证书**的落地方式，并把「只有 Windows 有 TLS」当成和 `runtime/net.cpp`
> 同一条平台边界如实写下。

## 1. 落地的东西

| 文件 | 内容 |
|---|---|
| `cpp/runtime/tls.h/.cpp` | C ABI：`thesis_tls_connect(host, port, verify, &code)` / `send` / `recv` / `close` / `peer_subject`。SChannel（`secur32` + `crypt32`），SNI、系统根证书链、主机名校验、TLS 1.2+。非 Windows 全部返回 `Unsupported` |
| `cpp/runtime/http.cpp` | `parseUrl` 接受 `https`（默认 443，`Url::tls`）；请求驱动在 TLS 连接上用 `thesis_tls_send/recv`，证书失败回 `HttpError.Tls` |
| `cpp/src/thesis/jit.cpp` | 注册 `thesis_tls_*`，`thesis run` / `thesis test` 的 JIT 路径能解析符号 |
| `cpp/src/thesis/toolchain.cpp` | Windows 产物链接 `-lsecur32 -lcrypt32`（系统库，非第三方依赖） |
| `cpp/tests/tls.cpp` | ctest `tls_runtime`：明文端口必须报 `HandshakeFailed`；`example.com:443` 完成握手并收到 `HTTP/1.1 200`；`self-signed.badssl.com` / `wrong.host.badssl.com` 必须报 `CertificateInvalid`；null/已关闭句柄、`max_bytes <= 0`、幂等关闭；无外网 SKIP |
| `cpp/tests/http.cpp` | `http_client` 新增「`https` 对着明文端口 → `Tls`」；`http_runtime` 的 URL 用例改成 https 合法、端口 443 |
| `specs/tls-design.md` | 设计稿：为什么 SChannel、信任根、错误映射、与 HTTP 的接入点、已知缺口 |

## 2. 实测（2026-11-19，Windows 11 / MSVC 18 / LLVM 23.1.5）

```text
ctest --test-dir build                 51/51 通过（含 http_runtime / http_client / tls_runtime）
thesis test examples                   1720 条通过（基线 1704 + http-client 16）
thesis run examples/http-client.ths https://example.com/
  GET https://example.com/
  status 200, body 577 bytes            exit 0
```

`tls_runtime` 的外网段输出（有外网时）：

```text
self-signed.badssl.com：拒绝（原因码 1）
wrong.host.badssl.com：拒绝（原因码 1）
对端证书 subject：example.com
响应首行：HTTP/1.1 200 OK
```

## 3. 边界与没做的事

- **只有 Windows**：SChannel 是 Windows 系统组件；其他平台每个入口返回
  `Unsupported`，`http_get("https://…")` 回报 `HttpError.Tls`。和
  `runtime/net.cpp` 的真套接字「只有 `_WIN32` 分支」是同一条边界。
- **没有 TLS 服务端**：`Net` 仍然只做明文监听；`https` 只覆盖客户端。
- **没有 ALPN / 0-RTT / 会话票据**；TLS 1.2 / 1.3 由 SChannel 协商。
- **`verify=0` 只在 C ABI 上存在**，语言层没有开关；测试用它证明「跳过校验
  不等于跳过握手」。
- **测试依赖外网**：`example.com` 与 badssl 两条在线用例在无外网时 SKIP；
  本地明文端口那条始终跑。
- **HTTP/2、连接池、keep-alive、重定向、gzip 仍未做**（PHASE-6.2 §5 的另外两条）。