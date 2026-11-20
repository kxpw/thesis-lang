// TLS 客户端（ROADMAP 6.2 的未完成项）的运行期一侧：Windows SChannel + 阻塞 TCP。
// 设计见 specs/tls-design.md。
//
// 三件在这里说清的事：
//
// 1. **零第三方依赖**：TLS 1.2/1.3 来自 Windows 自带的 SChannel（`secur32` 的
//    `Microsoft Unified Security Protocol Provider` 安全包），信任根是系统
//    `ROOT` 存储，链校验用 `crypt32`。仓库里没有、也不该有 openssl / mbedtls
//    这类依赖（设计稿 §1）。
// 2. **TCP 是借来的**：连接走 `thesis_net_connect_raw(nullptr, …)`，读写走
//    `thesis_net_send_raw` / `thesis_net_recv_raw`，`net.cpp` 一行不改。SChannel
//    在这里只做「握手令牌的编解码 + 记录层」：`InitializeSecurityContext` 的
//    输入输出 `SECBUFFER_TOKEN` 由这里自己搬，所以 TLS 不碰套接字选项，也不
//    需要 SChannel 的「把 socket 交给我」那条路。
// 3. **证书校验自己做**：`SCH_CRED_MANUAL_CRED_VALIDATION` 让 SChannel 只把
//    证书交出来，链和主机名的判断由 `CertGetCertificateChain` +
//    `CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL)` 完成。这样
//    「链断了」和「主机名不符」都能**确定地**映射成 `CertificateInvalid`，
//    而不是靠猜 SChannel 的错误码；`verify=0` 跳过这一步，只给测试用
//    （设计稿 §2.3：语言层不暴露）。

#include "tls.h"
#include "tls_client_registry.h"
#include "tls_client_portable.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <array>
#include <cstdlib>
#include <fstream>
#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "bytes.h"
#include "memory.h"
#include "net.h"
#include "sched.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef SECURITY_WIN32
#define SECURITY_WIN32
#endif
#include <windows.h>
#include <schannel.h>
#include <security.h>
#include <wincrypt.h>
#endif

namespace {

// ---- 原因码（与 tls.h 和规范表一致；-1 = 成功）----

constexpr int64_t kSuccess = -1;

enum : int64_t {
  kHandshakeFailed = 0,
  kCertificateInvalid = 1,
  kSendFailed = 2,
  kRecvFailed = 3,
  kClosed = 4,
  kUnsupported = 5,
  kOutOfMemory = 6,
};

int64_t fail(int64_t *errorCode, int64_t code) noexcept {
  if (errorCode != nullptr) *errorCode = code;
  return -1;
}

void *failPointer(int64_t *errorCode, int64_t code) noexcept {
  if (errorCode != nullptr) *errorCode = code;
  return nullptr;
}

std::string borrowedText(const void *text) noexcept {
  if (text == nullptr) return {};
  return std::string(thesis_text_data(text),
                     static_cast<size_t>(thesis_text_byte_length(text)));
}

/// 单次写的上限与 `net_recv` 的上限同一个量级：不给「2 GiB 一次写」留路。
constexpr int64_t kMaxSendBytes = 16 * 1024 * 1024;
/// 每次从 TCP 读的块。SChannel 的记录上限是 16 KiB 明文 + 2048 开销，留足余量。
constexpr int64_t kReadChunk = 16 * 1024;
/// 单个待处理缓冲的上限。合法情况下它永远到不了这么大（一条记录 ≤ 18 KiB，
/// 握手消息也在几十 KiB 内），这条护栏挡的是「对端一直发字节却拼不出完整记录」
/// 导致的无限增长 —— 那是内存放大型的拒绝服务。
constexpr size_t kMaxPendingBytes = 1024 * 1024;
/// 握手阶段的 `SO_RCVTIMEO` 兜底。数据阶段恢复成无限等（与 `net` 一致）。
constexpr int64_t kHandshakeTimeoutMs = 30000;

#ifdef _WIN32

// ---- 连接句柄 ----

/// 上下文请求标志。握手和「发 close_notify」两处都用这一份 —— 两处不一致是
/// 一类只在关闭时炸的错误（`InitializeSecurityContext` 会因为没有
/// `ISC_REQ_ALLOCATE_MEMORY` 而写出到未分配的缓冲）。
constexpr ULONG kContextFlags =
    ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
    ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM |
    ISC_REQ_MANUAL_CRED_VALIDATION;

struct ExplicitChainEngine;
std::atomic<int64_t> g_tlsStorage{0};
struct TlsConnection {
  TlsConnection();
  void *net = nullptr;            // Assigned before publication, then immutable.
  std::atomic<bool> closed{false};
  std::atomic_flag busy = ATOMIC_FLAG_INIT;
  std::unique_ptr<ExplicitChainEngine> roots;
  ~TlsConnection();
  bool handshakeDone = false;
  bool peerClosed = false;        // Authenticated close_notify only.
  uint64_t handshakeBytes = 0;
  std::chrono::steady_clock::time_point handshakeDeadline;
  int64_t handshakeError = kHandshakeFailed;  // 握手失败时的原因码（见 classifyHandshakeError）
  CredHandle credential{};
  bool haveCredential = false;
  CtxtHandle context{};
  bool haveContext = false;
  SecPkgContext_StreamSizes sizes{};
  std::wstring target;            // SNI / 证书主机名校验用的宽字符主机名
  std::vector<char> cipher;       // 已从 TCP 读到、还没解密的字节
  std::vector<char> plain;        // 已解密、还没交给调用者的字节
  size_t plainOffset = 0;
  std::string subject;            // 对端证书 subject（UTF-8）
};

// The fixed registry metadata outlives scheduler/poller shutdown. Closed entries
// are reclaimed immediately; process-exit cleanup must not start new I/O.
auto &g_connections = *new thesis::tls_client::Registry<TlsConnection>;
using TlsOperation = thesis::tls_client::Operation<TlsConnection>;

bool usable(const TlsConnection *conn) noexcept {
  return conn != nullptr && !conn->closed.load(std::memory_order_acquire);
}

// ---- 借来的 TCP 原语 ----

/// 把裸字节写进 TCP。`net_send_raw` 收的是 `Bytes*`，所以这里造一个再放掉。
bool sendRaw(TlsConnection *conn, const char *data, size_t length) noexcept {
  void *payload = thesis_bytes_from_raw(data, static_cast<int64_t>(length));
  if (payload == nullptr) return false;
  int64_t code = kSuccess;
  const int64_t sent = thesis_net_send_raw(nullptr, conn->net, payload, &code);
  thesis_release(payload);
  return sent == static_cast<int64_t>(length);
}

/// 从 TCP 读一块追加到 `target`。返回 1 = 读到字节，0 = 对端关了，-1 = 出错。
///
/// 为什么收一个目标缓冲而不是写死在 `conn->cipher`：握手阶段读到的字节要交给
/// `InitializeSecurityContext`（它自己消费），数据阶段读到的才是要给
/// `DecryptMessage` 的密文。混用会让第一条记录被握手吞掉。
int readInto(TlsConnection *conn, std::vector<char> *target) noexcept {
  int64_t code = kSuccess;
  void *chunk = thesis_net_recv_raw(nullptr, conn->net, kReadChunk, &code);
  if (chunk == nullptr) return -1;
  const int64_t length = thesis_bytes_length(chunk);
  if (length > 0) {
    if (!conn->handshakeDone) {
      conn->handshakeBytes += static_cast<uint64_t>(length);
      if (conn->handshakeBytes > kMaxPendingBytes) { thesis_release(chunk); return -1; }
    }
    // 护栏（见 kMaxPendingBytes）：拼不出完整记录就一直攒 = 内存放大。
    if (target->size() + static_cast<size_t>(length) > kMaxPendingBytes) {
      thesis_release(chunk);
      return -1;
    }
    target->insert(target->end(), thesis_bytes_data(chunk),
                   thesis_bytes_data(chunk) + length);
  }
  thesis_release(chunk);
  return length > 0 ? 1 : 0;
}

int readRaw(TlsConnection *conn) noexcept { return readInto(conn, &conn->cipher); }

// ---- 证书校验（设计稿 §2）----

/// 把 UTF-16 转成 UTF-8。证书 subject 可能是非 ASCII（C=CN、O=中文机构）。
std::string toUtf8(const wchar_t *wide) {
  if (wide == nullptr || *wide == L'\0') return {};
  // `needed` 含结尾的那个 NUL，所以缓冲要按 `needed` 分配、再缩到 `needed - 1`：
  // 按 `needed - 1` 分配会让 `WideCharToMultiByte` 多写一个字节出去。
  const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1) return {};
  std::string out(static_cast<size_t>(needed), '\0');
  if (::WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr) != needed)
    return {};
  out.resize(static_cast<size_t>(needed - 1));
  return out;
}

std::string certSubject(PCCERT_CONTEXT certificate) {
  if (certificate == nullptr) return {};
  const DWORD needed = ::CertGetNameStringW(certificate, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0,
                                            nullptr, nullptr, 0);
  if (needed <= 1) return {};
  std::vector<wchar_t> buffer(needed, L'\0');
  if (::CertGetNameStringW(certificate, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr,
                           buffer.data(), needed) <= 1)
    return {};
  return toUtf8(buffer.data());
}

/// 系统根证书建链 + `CERT_CHAIN_POLICY_SSL`（含主机名）。返回 true = 可信。
///
/// 为什么用 SSL 策略而不是只比 SAN：策略里已经带了「服务器用途 EKU」
/// （`szOID_PKIX_KP_SERVER_AUTH`）、有效期、链式信任和 `pwszServerName` 的
/// 主机名匹配，一次调用把四件事说完，比自己拼 `CertFindExtension` 少一处
/// 会写错的地方。
struct ExplicitChainEngine {
  HCERTSTORE roots = nullptr;
  HCERTCHAINENGINE engine = nullptr;
  ~ExplicitChainEngine() {
    if (engine) ::CertFreeCertificateChainEngine(engine);
    if (roots) ::CertCloseStore(roots, 0);
  }
  bool configure(const char *path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::string pem;
    std::array<char, 8192> input{};
    while (file.read(input.data(), input.size()) || file.gcount()) {
      if (pem.size() + static_cast<size_t>(file.gcount()) > 16 * 1024 * 1024) return false;
      pem.append(input.data(), static_cast<size_t>(file.gcount()));
    }
    if (!file.eof()) return false;
    roots = ::CertOpenStore(CERT_STORE_PROV_MEMORY, X509_ASN_ENCODING, 0, CERT_STORE_CREATE_NEW_FLAG, nullptr);
    if (!roots) return false;
    constexpr std::string_view begin = "-----BEGIN CERTIFICATE-----";
    constexpr std::string_view end = "-----END CERTIFICATE-----";
    size_t position = 0, count = 0;
    while ((position = pem.find(begin, position)) != std::string::npos) {
      const auto finish = pem.find(end, position + begin.size());
      if (finish == std::string::npos) return false;
      const auto length = finish + end.size() - position;
      DWORD decoded = 0;
      if (!::CryptStringToBinaryA(pem.data() + position, static_cast<DWORD>(length),
                                  CRYPT_STRING_BASE64HEADER, nullptr, &decoded, nullptr, nullptr)) return false;
      std::vector<BYTE> certificate(decoded);
      if (!::CryptStringToBinaryA(pem.data() + position, static_cast<DWORD>(length),
                                  CRYPT_STRING_BASE64HEADER, certificate.data(), &decoded, nullptr, nullptr) ||
          !::CertAddEncodedCertificateToStore(roots, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                              certificate.data(), decoded, CERT_STORE_ADD_ALWAYS, nullptr)) return false;
      ++count;
      position = finish + end.size();
    }
    if (!count) return false;
    CERT_CHAIN_ENGINE_CONFIG configuration{};
    configuration.cbSize = sizeof(configuration);
    configuration.hExclusiveRoot = roots; // Memory-only, never mutates the OS trust store.
    configuration.dwUrlRetrievalTimeout = 500;
    return ::CertCreateCertificateChainEngine(&configuration, &engine) == TRUE;
  }
};

bool certificateTrusted(PCCERT_CONTEXT certificate, const std::wstring &host,
                         HCERTCHAINENGINE engine) {
  if (certificate == nullptr || host.empty()) return false;

  CERT_CHAIN_PARA parameters{};
  parameters.cbSize = sizeof(parameters);
  LPSTR usage = const_cast<LPSTR>(szOID_PKIX_KP_SERVER_AUTH);
  parameters.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
  parameters.RequestedUsage.Usage.cUsageIdentifier = 1;
  parameters.RequestedUsage.Usage.rgpszUsageIdentifier = &usage;

  PCCERT_CHAIN_CONTEXT chain = nullptr;
  if (!::CertGetCertificateChain(engine, certificate, nullptr, nullptr, &parameters, 0,
                                 nullptr, &chain))
    return false;

  CERT_CHAIN_POLICY_PARA policy{};
  policy.cbSize = sizeof(policy);
  SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl{};
  ssl.cbSize = sizeof(ssl);
  ssl.dwAuthType = AUTHTYPE_SERVER;
  ssl.pwszServerName = const_cast<wchar_t *>(host.c_str());
  policy.pvExtraPolicyPara = &ssl;

  CERT_CHAIN_POLICY_STATUS status{};
  status.cbSize = sizeof(status);
  const BOOL ok = ::CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &status);
  ::CertFreeCertificateChain(chain);
  return ok == TRUE && status.dwError == 0;
}

// ---- 握手 ----

/// 把 SChannel 的错误码折成两个 TLS 侧的原因码。
///
/// 证书类错误（`SEC_E_UNTRUSTED_ROOT` / `SEC_E_CERT_*` / `SEC_E_WRONG_PRINCIPAL`）
/// 映射成 `CertificateInvalid`，其余（协议版本不匹配、记录非法、对端根本不是
/// TLS）一律 `HandshakeFailed`。这一层只是**兜底**：`verify=1` 时真正的判断在
/// `certificateTrusted`，因为 `SCH_CRED_MANUAL_CRED_VALIDATION` 让 SChannel 把
/// 证书原样交出来、自己不判。
int64_t classifyHandshakeError(SECURITY_STATUS status) noexcept {
  switch (static_cast<SECURITY_STATUS>(status)) {
    case SEC_E_UNTRUSTED_ROOT:
    case SEC_E_CERT_UNKNOWN:
    case SEC_E_WRONG_PRINCIPAL:
    case SEC_E_CERT_EXPIRED:
      return kCertificateInvalid;
    default:
      return kHandshakeFailed;
  }
}

/// 完成握手。成功返回 true 并把 `conn->cipher` 里剩下的字节留给数据阶段。
bool performHandshake(TlsConnection *conn, const std::string &host, bool verify) {
  SCHANNEL_CRED credential{};
  credential.dwVersion = SCHANNEL_CRED_VERSION;
  // MANUAL_CRED_VALIDATION：证书由我们校验（见上）。NO_DEFAULT_CREDS：绝不用
  // 客户端证书 —— 语言层没有「给客户端证书」这件事（设计稿 §5 已知缺口）。
  credential.dwFlags = SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS;
  credential.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT;
#ifdef SP_PROT_TLS1_3_CLIENT
  credential.grbitEnabledProtocols |= SP_PROT_TLS1_3_CLIENT;
#endif

  TimeStamp expiry{};
  // 先用「TLS 1.2 + TLS 1.3」申请凭据；老系统 / 被策略禁掉的 TLS 1.3 会让
  // `AcquireCredentialsHandle` 直接拒。拒了就退到 TLS 1.2 再来一次 —— 要求是
  // 「TLS 1.2+」，不是「必须 1.3」，退一步仍是合规的降级，而不是失败。
  if (::AcquireCredentialsHandleW(nullptr, const_cast<SEC_WCHAR *>(UNISP_NAME_W),
                                  SECPKG_CRED_OUTBOUND, nullptr, &credential, nullptr, nullptr,
                                  &conn->credential, &expiry) != SEC_E_OK) {
    // 退回纯 TLS 1.2 再试一次（见上方注释）。
    credential.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT;
    if (::AcquireCredentialsHandleW(nullptr, const_cast<SEC_WCHAR *>(UNISP_NAME_W),
                                    SECPKG_CRED_OUTBOUND, nullptr, &credential, nullptr, nullptr,
                                    &conn->credential, &expiry) != SEC_E_OK)
      return false;
  }
  conn->haveCredential = true;

  // 目标名同时是 SNI 和证书主机名校验的输入：SChannel 拿它发 server_name。
  // 逐字节展宽 = 只支持 ASCII 主机名。国际化域名要先在调用侧转 punycode
  // （`Text` 是 UTF-8，展宽一个 3 字节的码点会得到 3 个错字符，那是错的，
  // 所以宁可不猜）：设计稿 §5 已知缺口。
  conn->target = std::wstring(host.begin(), host.end());

  std::vector<char> incoming;  // 握手期间收到、还没被 SChannel 消费的字节
  bool first = true, completed = false;
  while (std::chrono::steady_clock::now() < conn->handshakeDeadline) {
    SecBuffer outBuffer{0, SECBUFFER_TOKEN, nullptr};
    SecBufferDesc outDesc{SECBUFFER_VERSION, 1, &outBuffer};
    SecBuffer inBuffers[2] = {{0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}};
    SecBufferDesc inDesc{SECBUFFER_VERSION, 2, inBuffers};
    if (!first && !incoming.empty()) {
      inBuffers[0].BufferType = SECBUFFER_TOKEN;
      inBuffers[0].pvBuffer = incoming.data();
      inBuffers[0].cbBuffer = static_cast<unsigned long>(incoming.size());
    }

    ULONG attributes = 0;
    TimeStamp lifetime{};
    CtxtHandle *newContext = first ? &conn->context : nullptr;
    CtxtHandle *context = first ? nullptr : &conn->context;
    const SECURITY_STATUS status = ::InitializeSecurityContextW(
        &conn->credential, context, const_cast<SEC_WCHAR *>(conn->target.c_str()), kContextFlags, 0,
        0, first ? nullptr : &inDesc, 0, newContext, &outDesc, &attributes, &lifetime);
    if (first) conn->haveContext = true;
    first = false;

    // 本轮令牌先发出去（不管随后是继续还是失败，SChannel 已经生成了它）。
    // `ISC_REQ_ALLOCATE_MEMORY` 让 SChannel 分配令牌，所以只要 `pvBuffer` 非空
    // 就必须 `FreeContextBuffer`，哪怕 `cbBuffer` 是 0（空令牌也占着一块）。
    if (outBuffer.pvBuffer != nullptr) {
      const bool sent =
          outBuffer.cbBuffer == 0 ||
          sendRaw(conn, static_cast<const char *>(outBuffer.pvBuffer), outBuffer.cbBuffer);
      ::FreeContextBuffer(outBuffer.pvBuffer);
      outBuffer.pvBuffer = nullptr;
      if (!sent) return false;
    }

    // 结算输入。两种情况的区别是握手最容易写错的地方：
    //
    //   * `SEC_E_INCOMPLETE_MESSAGE`：SChannel **一点都没消费**，缓冲区必须原样
    //     留着，接着往后面追加，再把整块重递一次。这时清空就等于把半条消息丢了。
    //   * 其余状态：它消费了前缀，剩下的（如果有）在 `SECBUFFER_EXTRA` 里，
    //     `cbBuffer` 是剩下的字节数，删掉前缀即可。
    if (status != SEC_E_INCOMPLETE_MESSAGE) {
      size_t consumed = incoming.size();
      if (inBuffers[1].BufferType == SECBUFFER_EXTRA &&
          inBuffers[1].cbBuffer <= incoming.size())
        consumed = incoming.size() - inBuffers[1].cbBuffer;
      incoming.erase(incoming.begin(), incoming.begin() + static_cast<std::ptrdiff_t>(consumed));
    }

    if (status == SEC_E_OK) {
      // 握手完成：剩下的字节是第一条应用记录，交给数据阶段。
      conn->cipher.insert(conn->cipher.end(), incoming.begin(), incoming.end());
      completed = true;
      break;
    }
    if (status == SEC_I_INCOMPLETE_CREDENTIALS) return false;  // 要求客户端证书

    const bool retry = status == SEC_I_CONTINUE_NEEDED || status == SEC_E_INCOMPLETE_MESSAGE;
    if (!retry) {
      conn->handshakeError = classifyHandshakeError(status);
      return false;
    }
    // 记录没读全时**必须**继续读，哪怕缓冲区非空；其余情况只在空时才读。
    if (status == SEC_E_INCOMPLETE_MESSAGE || incoming.empty()) {
      if (readInto(conn, &incoming) <= 0) return false;  // 对端关了或读失败
    }
    thesis_safepoint();
  }
  if (!completed || !conn->haveContext) return false;

  // 握手后的记录层参数（头/尾长度、单条记录明文上限）。
  if (::QueryContextAttributesW(&conn->context, SECPKG_ATTR_STREAM_SIZES, &conn->sizes) != SEC_E_OK)
    return false;

  // 对端证书：先记下 subject（诊断用），再按 `verify` 决定是否校验。
  PCCERT_CONTEXT certificate = nullptr;
  if (::QueryContextAttributesW(&conn->context, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &certificate) ==
      SEC_E_OK) {
    std::unique_ptr<const CERT_CONTEXT, decltype(&::CertFreeCertificateContext)> ownedCertificate(
        certificate, &::CertFreeCertificateContext);
    conn->subject = certSubject(certificate);
    const bool trusted = verify ? certificateTrusted(certificate, conn->target,
                                                      conn->roots ? conn->roots->engine : nullptr) : true;
    if (!trusted) {
      // 证书拿到了但链/主机名不合策略：这是**确定**的分类，不是猜的。
      conn->handshakeError = kCertificateInvalid;
      return false;
    }
  } else if (verify) {
    // 要校验却拿不到证书：不猜，直接拒绝（设计稿 §3 的兜底映射）。
    conn->handshakeError = kCertificateInvalid;
    return false;
  }
  return std::chrono::steady_clock::now() < conn->handshakeDeadline;
}

/// 释放 SChannel 侧与 TCP 侧的全部资源。尽力发一个 close_notify（对端能立刻
/// 知道是「正常关闭」而不是「截断」）。
void shutdownConnection(TlsConnection *conn) noexcept {
  if (conn->net) thesis_net_set_deadline_ms(conn->net, 500);
  if (conn->haveContext) {
    DWORD shutdown = SCHANNEL_SHUTDOWN;
    SecBuffer alert{sizeof(shutdown), SECBUFFER_TOKEN, &shutdown};
    SecBufferDesc alertDesc{SECBUFFER_VERSION, 1, &alert};
    if (::ApplyControlToken(&conn->context, &alertDesc) == SEC_E_OK) {
      SecBuffer outBuffer{0, SECBUFFER_TOKEN, nullptr};
      SecBufferDesc outDesc{SECBUFFER_VERSION, 1, &outBuffer};
      ULONG attributes = 0;
      TimeStamp lifetime{};
      const SECURITY_STATUS status =
          ::InitializeSecurityContextW(&conn->credential, &conn->context,
                                       const_cast<SEC_WCHAR *>(conn->target.c_str()),
                                       kContextFlags, 0, 0, nullptr, 0, nullptr, &outDesc,
                                       &attributes, &lifetime);
      if ((status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED) && outBuffer.cbBuffer > 0 &&
          outBuffer.pvBuffer != nullptr)
        sendRaw(conn, static_cast<const char *>(outBuffer.pvBuffer), outBuffer.cbBuffer);
      if (outBuffer.pvBuffer != nullptr) ::FreeContextBuffer(outBuffer.pvBuffer);
    }
    ::DeleteSecurityContext(&conn->context);
    conn->haveContext = false;
  }
  if (conn->haveCredential) {
    ::FreeCredentialsHandle(&conn->credential);
    conn->haveCredential = false;
  }
  if (conn->net != nullptr) {
    thesis_net_close_raw(nullptr, conn->net);
    // Keep the never-reused token immutable for concurrent deadline setters.
    // Repeated close/deadline operations on a removed net token are no-ops.
  }
  conn->cipher.clear();
  conn->plain.clear();
  conn->plainOffset = 0;
}

TlsConnection::TlsConnection() { g_tlsStorage.fetch_add(1, std::memory_order_relaxed); }
TlsConnection::~TlsConnection() {
  shutdownConnection(this);
  g_tlsStorage.fetch_sub(1, std::memory_order_relaxed);
}

void *tlsConnect(const std::string &host, int64_t port, bool verify, int64_t *errorCode,
                 int64_t timeoutMs = 0) {
  if (host.empty() || host.size() > 253 || host.find('\0') != std::string::npos)
    return failPointer(errorCode, kHandshakeFailed);
  if (port <= 0 || port > 65535) return failPointer(errorCode, kHandshakeFailed);

  // 底层 TCP：复用 `net.cpp` 的真路径，句柄只透传。
  auto owned = std::make_shared<TlsConnection>();
  owned->handshakeDeadline = std::chrono::steady_clock::now() +
      std::chrono::milliseconds(timeoutMs > 0 ? timeoutMs : kHandshakeTimeoutMs);
  if (verify) {
    const char *configured = std::getenv("THESIS_TLS_CA_FILE");
    if (!configured) configured = std::getenv("SSL_CERT_FILE");
    if (configured) {
      owned->roots = std::make_unique<ExplicitChainEngine>();
      if (!*configured || !owned->roots->configure(configured))
        return failPointer(errorCode, kCertificateInvalid);
    }
  }
  void *hostText = thesis_text_from_utf8(host.data(), static_cast<int64_t>(host.size()));
  int64_t netCode = kSuccess;
  const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(
      owned->handshakeDeadline - std::chrono::steady_clock::now()).count();
  if (remaining <= 0) { thesis_release(hostText); return failPointer(errorCode, kHandshakeFailed); }
  void *tcp = thesis_net_connect_timeout_raw(nullptr, hostText, port,
      remaining, &netCode);
  thesis_release(hostText);
  if (tcp == nullptr) {
    // DNS 失败 / 连不上 / 端口没人听：都是「握不上手」，这个枚举里没有
    // ConnectFailed（设计稿 §3 的映射表）。
    return failPointer(errorCode, kHandshakeFailed);
  }

  TlsConnection *conn = owned.get();
  conn->net = tcp;
  // 握手阶段给一个兜底超时；握手完恢复成无限等（与 `net` 的阻塞语义一致）。
  thesis_net_set_recv_timeout_ms(tcp, kHandshakeTimeoutMs);

  if (!performHandshake(conn, host, verify)) {
    const int64_t code = conn->handshakeError;
    shutdownConnection(conn);
    conn->closed = true;
    return failPointer(errorCode, code);
  }

  thesis_net_set_recv_timeout_ms(tcp, 0);  // 0 = 不超时
  if (timeoutMs <= 0) thesis_net_set_deadline_ms(tcp, 0);
  conn->handshakeDone = true;
  return g_connections.publish(std::move(owned));
}

int64_t tlsSend(TlsConnection *conn, const char *data, int64_t length,
                int64_t *errorCode) {
  if (!usable(conn) || !conn->handshakeDone) return fail(errorCode, kClosed);
  if (length < 0 || (data == nullptr && length > 0)) return fail(errorCode, kSendFailed);
  if (length > kMaxSendBytes) return fail(errorCode, kSendFailed);
  // `cbMaximumMessage` 是 SChannel 给的单条记录明文上限（通常 16384）。取不到
  // 就等于「不知道能写多少」，硬写会写出非法记录，所以宁可失败。
  if (conn->sizes.cbMaximumMessage == 0) return fail(errorCode, kSendFailed);
  int64_t total = 0;
  while (total < length) {
    const int64_t chunk = std::min<int64_t>(length - total, conn->sizes.cbMaximumMessage);
    const size_t recordLength =
        conn->sizes.cbHeader + static_cast<size_t>(chunk) + conn->sizes.cbTrailer;
    std::vector<char> record(recordLength);
    SecBuffer buffers[4] = {
        {conn->sizes.cbHeader, SECBUFFER_STREAM_HEADER, record.data()},
        {static_cast<unsigned long>(chunk), SECBUFFER_DATA, record.data() + conn->sizes.cbHeader},
        {conn->sizes.cbTrailer, SECBUFFER_STREAM_TRAILER,
         record.data() + conn->sizes.cbHeader + chunk},
        {0, SECBUFFER_EMPTY, nullptr}};
    std::memcpy(buffers[1].pvBuffer, data + total, static_cast<size_t>(chunk));
    SecBufferDesc desc{SECBUFFER_VERSION, 4, buffers};
    if (::EncryptMessage(&conn->context, 0, &desc, 0) != SEC_E_OK)
      return fail(errorCode, kSendFailed);
    const size_t written = buffers[0].cbBuffer + buffers[1].cbBuffer + buffers[2].cbBuffer;
    if (!sendRaw(conn, record.data(), written)) return fail(errorCode, kSendFailed);
    total += chunk;
  }
  return total;
}

/// 把 `conn->plain` 里的前 `limit` 字节交出去（`Bytes*`，调用者持有）。
void *takePlain(TlsConnection *conn, size_t limit) noexcept {
  const size_t available = conn->plain.size() - conn->plainOffset;
  const size_t take = std::min(available, limit);
  void *out = thesis_bytes_from_raw(conn->plain.data() + conn->plainOffset,
                                    static_cast<int64_t>(take));
  conn->plainOffset += take;
  if (conn->plainOffset >= conn->plain.size()) {
    conn->plain.clear();
    conn->plainOffset = 0;
  }
  return out;
}

void *tlsRecv(TlsConnection *conn, int64_t maxBytes, int64_t *errorCode) {
  if (!usable(conn) || !conn->handshakeDone) return failPointer(errorCode, kClosed);
  if (maxBytes <= 0) return failPointer(errorCode, kRecvFailed);
  const size_t limit = static_cast<size_t>(
      std::min<int64_t>(maxBytes, 16 * 1024 * 1024));

  for (;;) {
    // 1) 已经解出来的明文先交出去。
    if (conn->plainOffset < conn->plain.size()) return takePlain(conn, limit);
    // 2) 对端已经关了：`Ok(b"")`，和 `net_recv` 的 EOF 约定一致（设计稿 §3）。
    if (conn->peerClosed) return thesis_bytes_from_raw(nullptr, 0);

    // 3) 有密文就解一条记录。
    if (!conn->cipher.empty()) {
      std::vector<char> buffer(conn->cipher);
      SecBuffer buffers[4] = {
          {static_cast<unsigned long>(buffer.size()), SECBUFFER_DATA, buffer.data()},
          {0, SECBUFFER_EMPTY, nullptr},
          {0, SECBUFFER_EMPTY, nullptr},
          {0, SECBUFFER_EMPTY, nullptr}};
      SecBufferDesc desc{SECBUFFER_VERSION, 4, buffers};
      const SECURITY_STATUS status = ::DecryptMessage(&conn->context, &desc, 0, nullptr);
      if (status == SEC_E_INCOMPLETE_MESSAGE) {
        // 记录没读全：接着读，密文留着。
        const int read = readRaw(conn);
        if (read < 0) return failPointer(errorCode, kRecvFailed);
        if (read == 0) return failPointer(errorCode, kRecvFailed); // Truncated TLS record.
        continue;
      }
      if (status == SEC_I_CONTEXT_EXPIRED) {  // 对端 close_notify
        conn->peerClosed = true;
        conn->cipher.clear();
        continue;
      }
      if (status == SEC_I_RENEGOTIATE) {
        // 服务端发起的重协商：6.2 不做（设计稿 §5 已知缺口），按读失败报。
        return failPointer(errorCode, kRecvFailed);
      }
      if (status != SEC_E_OK) return failPointer(errorCode, kRecvFailed);

      // 解出来的东西按 SECBUFFER_DATA 收，剩下的密文按 SECBUFFER_EXTRA 留住。
      std::vector<char> leftover;
      for (int i = 0; i < 4; ++i) {
        if (buffers[i].BufferType == SECBUFFER_DATA && buffers[i].cbBuffer > 0)
          conn->plain.insert(conn->plain.end(), static_cast<const char *>(buffers[i].pvBuffer),
                             static_cast<const char *>(buffers[i].pvBuffer) + buffers[i].cbBuffer);
        else if (buffers[i].BufferType == SECBUFFER_EXTRA && buffers[i].cbBuffer > 0)
          leftover.assign(static_cast<const char *>(buffers[i].pvBuffer),
                          static_cast<const char *>(buffers[i].pvBuffer) + buffers[i].cbBuffer);
      }
      conn->cipher.swap(leftover);
      continue;  // 回到 1)，可能有明文可交
    }

    // 4) 没有待解密的字节：从 TCP 读。
    const int read = readRaw(conn);
    if (read < 0) return failPointer(errorCode, kRecvFailed);
    if (read == 0) {
      // Only SEC_I_CONTEXT_EXPIRED authenticates TLS close_notify.
      return failPointer(errorCode, kRecvFailed);
    }
  }
}

#else  // !_WIN32

// ---- 非 Windows：每个入口都是 `Unsupported` ----
//
// 和 `net.cpp` 的真套接字边界一致：别的平台没有实现，但代码必须能编、测试
// 必须能跑（ctest 在非 Windows 上会走 SKIP 分支）。

#endif  // _WIN32

}  // namespace

// ---- C ABI (tls.h): validated tokens and leased controls ----
extern "C" void *thesis_tls_connect(const void *host, int64_t port, int64_t verify,
                                    int64_t *errorCode) noexcept {
  if (errorCode) *errorCode = kSuccess;
#ifndef _WIN32
  return thesis_portable_tls_connect(host, port, verify, 0, errorCode);
#else
  if (!host || thesis_text_byte_length(host) <= 0 || thesis_text_byte_length(host) > 253)
    return failPointer(errorCode, kHandshakeFailed);
  try { return tlsConnect(borrowedText(host), port, verify != 0, errorCode); }
  catch (const std::bad_alloc &) { return failPointer(errorCode, kOutOfMemory); }
  catch (...) { return failPointer(errorCode, kHandshakeFailed); }
#endif
}
extern "C" void *thesis_tls_connect_timeout(const void *host, int64_t port, int64_t verify,
                                            int64_t timeoutMs, int64_t *errorCode) noexcept {
  if (errorCode) *errorCode = kSuccess;
  if (!host || timeoutMs <= 0 || thesis_text_byte_length(host) <= 0 || thesis_text_byte_length(host) > 253)
    return failPointer(errorCode, kHandshakeFailed);
#ifndef _WIN32
  return thesis_portable_tls_connect(host, port, verify, timeoutMs, errorCode);
#else
  try { return tlsConnect(borrowedText(host), port, verify != 0, errorCode, timeoutMs); }
  catch (const std::bad_alloc &) { return failPointer(errorCode, kOutOfMemory); }
  catch (...) { return failPointer(errorCode, kHandshakeFailed); }
#endif
}
extern "C" int64_t thesis_tls_send(void *conn, const void *bytes, int64_t length,
                                   int64_t *errorCode) noexcept {
  if (errorCode) *errorCode = kSuccess;
#ifndef _WIN32
  return thesis_portable_tls_send(conn, bytes, length, errorCode);
#else
  try {
    TlsOperation operation(g_connections.get(conn));
    if (!operation) return fail(errorCode, kClosed);
    return tlsSend(operation.get(), static_cast<const char *>(bytes), length, errorCode);
  } catch (const std::bad_alloc &) { return fail(errorCode, kOutOfMemory); }
  catch (...) { return fail(errorCode, kSendFailed); }
#endif
}
extern "C" void *thesis_tls_recv(void *conn, int64_t maximum, int64_t *errorCode) noexcept {
  if (errorCode) *errorCode = kSuccess;
#ifndef _WIN32
  return thesis_portable_tls_recv(conn, maximum, errorCode);
#else
  try {
    TlsOperation operation(g_connections.get(conn));
    if (!operation) return failPointer(errorCode, kClosed);
    return tlsRecv(operation.get(), maximum, errorCode);
  } catch (const std::bad_alloc &) { return failPointer(errorCode, kOutOfMemory); }
  catch (...) { return failPointer(errorCode, kRecvFailed); }
#endif
}
extern "C" void thesis_tls_close(void *conn) noexcept {
#ifndef _WIN32
  thesis_portable_tls_close(conn);
#else
  try {
    auto owned = g_connections.remove(conn);
    if (!owned || owned->closed.exchange(true, std::memory_order_acq_rel)) return;
    TlsOperation operation(owned, true);
    if (operation) shutdownConnection(operation.get());
    else if (owned->net) thesis_net_close_raw(nullptr, owned->net);
  } catch (...) {}
#endif
}
extern "C" const void *thesis_tls_peer_subject(void *conn) noexcept {
#ifndef _WIN32
  return thesis_portable_tls_peer_subject(conn);
#else
  try {
    TlsOperation operation(g_connections.get(conn));
    auto *value = operation.get();
    if (!value || value->subject.empty()) return nullptr;
    return thesis_text_from_utf8(value->subject.data(), static_cast<int64_t>(value->subject.size()));
  } catch (...) { return nullptr; }
#endif
}
extern "C" void thesis_tls_set_recv_timeout_ms(void *conn, int64_t ms) noexcept {
#ifndef _WIN32
  thesis_portable_tls_set_recv_timeout_ms(conn, ms);
#else
  try {
    auto value = g_connections.get(conn);
    if (value && !value->closed && value->net) thesis_net_set_recv_timeout_ms(value->net, ms);
  } catch (...) {}
#endif
}
extern "C" void thesis_tls_set_deadline_ms(void *conn, int64_t ms) noexcept {
#ifndef _WIN32
  thesis_portable_tls_set_deadline_ms(conn, ms);
#else
  try {
    auto value = g_connections.get(conn);
    if (value && !value->closed && value->net) thesis_net_set_deadline_ms(value->net, ms);
  } catch (...) {}
#endif
}
extern "C" int64_t thesis_tls_live_connections() noexcept {
#ifndef _WIN32
  return thesis_portable_tls_live_connections();
#else
  try { return g_connections.size(); } catch (...) { return -1; }
#endif
}
extern "C" int64_t thesis_tls_live_storage() noexcept {
#ifndef _WIN32
  return thesis_portable_tls_live_storage();
#else
  return g_tlsStorage.load(std::memory_order_relaxed);
#endif
}
