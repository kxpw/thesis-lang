#pragma once

// HTTP/1.1 客户端（specs/stdlib2-design.md §4 定下的接口形状，交付在 6.2 之后）。
//
// 三件事在这里说清：
//
// 1. **传输层只借 `Net` 的原语**：`runtime/net.cpp` 的 `thesis_net_connect_raw` /
//    `send_raw` / `recv_raw` / `close_raw`，真网络传 `nullptr`。这里不打开任何
//    套接字，也不改 `net.cpp` —— 所以「客户端」和「服务端」共享同一套真/假分派，
//    而不是各写一份。
// 2. **HTTP/1.1，明文与 `https` 两条路**。`https://` 在连接后先走
//    `runtime/tls.h`（Windows SChannel；证书校验默认开启），再把 TLS 记录层
//    当成字节管道；握手/证书失败回报 `HttpError.Tls`，不假装成功。
// 3. **布局归发射器**：这里只回报「几个出口值 + 一个原因码」，`Result` 与
//    `HttpError` / `HttpResponse` 在 IR 里怎么装由 `emit_http.cpp` 决定
//    （和 `net.h` / `capability.h` 同一条约定）。
//
// 原因码（返回值）：-1 = 成功；0..5 与 `HttpError` 的变体顺序一致：
//   0 Connect / 1 Tls / 2 Timeout / 3 TooLarge / 4 BadUrl / 5 BadResponse。
//
// TCP/TLS connect, handshake, send and receive share a 30-second monotonic
// request budget. Reuse applies the remaining new-request budget, and stale GET
// retries do not reset it. Synchronous DNS is checked as soon as it returns.

#include <cstdint>
#include <string>
#include <vector>

// ---- 纯 C++ 的一侧：URL 解析、请求构造、响应解析 ----
//
// 这一半不碰 `thesis_*` 的任何东西，所以 `cpp/tests/http.cpp` 的 `http_runtime`
// 条目能直接调用它（不碰套接字、不建托管对象）。真套接字的驱动程序在下面
// 的 `extern "C"` 那一侧。

namespace thesis_http {

/// 响应上限 8 MiB（ROADMAP 6.2 的「上限」语义）。头和正文一起算。
/// 超了就是 `HttpError.TooLarge(url, limit)`，不是截断——截断会让读者以为
/// 拿到的是完整的正文。
constexpr int64_t kMaxResponseBytes = 8 * 1024 * 1024;

/// 一次 `recv` 最多读多少字节。和 `net_recv` 的调用一起决定了大响应要几轮。
constexpr int64_t kRecvChunkBytes = 64 * 1024;

/// 解析出来的 URL。只保留发请求真正需要的四样：主机、端口、请求目标。
struct Url {
  std::string host;    ///< 主机名或 IPv4 字面量（不带端口）。
  int64_t port = 80;   ///< 默认 80（`https` 时 443）。
  std::string target;  ///< 请求行里的目标：路径 + 可选 `?查询串`，不含 `#片段`。
  bool tls = false;    ///< `https://`：连接后先走 SChannel 握手（`runtime/tls.h`）。
};

enum class UrlOutcome {
  Ok,   ///< 解析成功（`Url::tls` 区分 http / https）。
  Tls,  ///< 历史值，保留给旧调用点；`parseUrl` 现在不返回它。
  Bad,  ///< 不是合法 URL（含空串、没 scheme、端口不是 1..65535）。
};

struct UrlResult {
  UrlOutcome outcome = UrlOutcome::Bad;
  Url url;
  /// `Bad` / `Tls` 时的原因（中文短句），进 `HttpError.BadUrl` 之外的诊断文本。
  std::string cause;
};

/// 解析 `http://host[:port][/path][?query]`。
///
/// 支持 `http` 与 `https`；`https` 记 `Url::tls`、默认端口 443。其余一切不合法
/// 形状报 `Bad`，并把原因写进 `cause`。规则刻意窄：不做百分号编码、不认 IPv6
/// 字面量、不认 `user:pass@`，因为这些在 6.2 的客户端里没有语义位置。
UrlResult parseUrl(const std::string &url);

/// 拼一个完整请求（含结尾空行，POST 还带正文）。
///
/// 头的顺序固定，`cpp/tests/http.cpp` 会逐字节钉住它：
///   `GET|POST <target> HTTP/1.1` / `Host` / `Accept` /（POST 的 `Content-Type`
///   与 `Content-Length`）。Standalone callers default to Connection: close;
/// runtime requests opt into bounded, exclusively leased keep-alive transport.
std::string buildRequest(const Url &url, bool post, const std::string &body,
                         const std::string &contentType, bool keep_alive = false);

/// 解析结果。`headers` 每项都是 `"Name: value"`——名字保留服务端给的大小写，
/// 查找时由调用方按大小写不敏感处理。
struct Response {
  int64_t status = 0;
  std::vector<std::string> headers;
  std::string body;
};

enum class ResponseOutcome {
  More,      ///< 还需要更多字节（流式路径的常态）。
  Done,      ///< 收完了，`response()` 可用。
  TooLarge,  ///< 超过 `limit`。
  Bad,       ///< 状态行/头/分块格式不对，或 `Content-Length` 没走完就断了。
};

/// 增量响应解析器。
///
/// 为什么是状态机而不是「收完再解析」：真套接字上「收完」不是一个事件——
/// 没有 `Content-Length` 的响应要一直读到对端关连接，而 `Content-Length` 与
/// chunked 两种长度又各有自己的终止条件。状态机让 `feed()` 每次只做能做的，
/// 由驱动循环决定还要不要再读。
///
/// 边界（写下来，别靠猜）：
///   * 总量上限 `limit`（默认 8 MiB）按**收到的字节**算，含头；
///   * 正文按 UTF-8 字节原样收集，不做编码转换；非 UTF-8 的正文到此为止
///     还是字节（`HttpResponse.body` 是 `Text`，这一层不校验）；
///   * chunked 的 trailer 头**丢弃**：`headers` 只装状态行之后、空行之前的那些；
///   * Chunk delimiters, message boundaries and trailers are validated.
///     TE/CL ambiguity and bytes following a complete response prevent reuse.
class ResponseParser {
 public:
  explicit ResponseParser(int64_t limit = kMaxResponseBytes);

  /// 喂入一段字节。`More` = 继续读；其余三种是终局（`TooLarge` / `Bad` 会写 `cause()`）。
  ResponseOutcome feed(const char *data, int64_t size);

  /// 对端关了写端（`net_recv` 读到 0 字节）。此时「读到关闭为止」的响应算完整。
  ResponseOutcome finish();

  const Response &response() const noexcept { return response_; }
  const std::string &cause() const noexcept { return cause_; }
  /// True only after a complete, self-delimited message without Connection: close.
  bool reusable() const noexcept { return state_ == State::Done && reusable_; }

 private:
  enum class State { Head, Fixed, ChunkSize, ChunkData, ChunkTrail, UntilClose, Done, Failed };

  ResponseOutcome advance();
  ResponseOutcome fail(ResponseOutcome outcome, std::string cause);
  bool parseHead(size_t headEnd);

  int64_t limit_;
  int64_t received_ = 0;
  std::string buffer_;   ///< 已经收到的全部字节（限上限之内）。
  size_t cursor_ = 0;    ///< 解析游标：`buffer_` 里还没处理到的位置。
  size_t headFrom_ = 0;  ///< 找 `\r\n\r\n` 的起点（找不到时只往后挪，不重扫）。
  State state_ = State::Head;
  int64_t remaining_ = 0;  ///< `Fixed` 还差多少字节；`ChunkData` 本块还差多少。
  Response response_;
  std::string cause_;
  bool reusable_ = false;
  ResponseOutcome failure_ = ResponseOutcome::Bad;
  unsigned informational_ = 0;
};

/// 「字节已经收全了」的一次性解析：`feed` + `finish`。
/// 测试与「从文件/内存里拿到的完整响应」走这条，和真套接字共用同一份状态机。
ResponseOutcome parseResponse(const std::string &raw, int64_t limit, Response *out,
                              std::string *cause);

/// 长度不敏感的比较用：把 ASCII 字母折成小写（头名大小写不敏感）。
std::string asciiLower(std::string text);

}  // namespace thesis_http

// ---- 能力管道那一侧 ----
//
// 真假 `Net` 的分别**在调用点**：`net == nullptr` 走真套接字，非 null 查这张
// 「预置响应」表。这和 `thesis_fake_fs_put` 是同一个形状——假网络只是输入。

extern "C" {

/// `fake_net_response(net, url, response) -> Net`：给假网络预置「这个 URL 回这个响应」。
///
/// `url` / `headers` / `body` 都是借用的：这里各拷一份**字节快照**进表，`net`
/// 原样返回（和 `thesis_fake_net_incoming` 一样让发射器把它当成一次自更新）。
/// 快照而不是 retain 引用，是因为这张表是**进程级**的：预置数据活到进程退出，
/// 若按住引用计数，`thesis test --leak-check` 会把每条用过它的 example 记成不平衡。
/// 命中时按调用方给的堆类型重建 `List<Text>` / `Text`，值语义与预置时一致
/// （`Text` 与 `List` 都是不可变的，所以快照与共享没有可观察的区别）。
void *thesis_fake_net_response_put(void *net, const void *url, int64_t status,
                                   void *headers, const void *body) noexcept;

/// 一次 GET（`body == nullptr`）或 POST（`body != nullptr`）请求。
///
/// 返回值是原因码（-1 = 成功，0..5 见文件头）。出口参数的约定：
///
/// | 原因码 | 填什么 |
/// |---|---|
/// | -1 成功 | `*out_status`、`*out_headers`（`List<Text>`，持有引用）、`*out_body`（`Text`，持有引用） |
/// | 0 Connect | `*out_text1` = 主机，`*out_text2` = 原因 |
/// | 1 Tls | `*out_text1` = URL，`*out_text2` = 原因 |
/// | 2 Timeout | `*out_text1` = URL，`*out_number` = 毫秒（当前不可达） |
/// | 3 TooLarge | `*out_text1` = URL，`*out_number` = 上限 |
/// | 4 BadUrl | `*out_text1` = URL |
/// | 5 BadResponse | `*out_text1` = URL，`*out_text2` = 原因 |
///
/// `headers_heap_type` 是发射器为 `List<Text>` 生成的动态堆类型——运行期要靠它
/// 把头列表建成一个**真的**托管列表（元素引用计数接得上），和
/// `thesis_text_lines` 的最后一个参数同一个来源。
int64_t thesis_http_request_raw(void *net, const void *url, const void *body,
                                const void *content_type, uint32_t headers_heap_type,
                                int64_t *out_status, void **out_headers, void **out_body,
                                void **out_text1, void **out_text2,
                                int64_t *out_number) noexcept;

}  // extern "C"
