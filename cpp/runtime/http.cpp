// HTTP/1.1 客户端的运行期一侧：URL 解析、请求构造、响应解析，以及一次请求的驱动。
// 设计见 specs/stdlib2-design.md §4（接口形状）与 specs/net-design.md §2（传输层原语）。
//
// 三条在这里说清的事：
//
// 1. **不打开套接字**：连接、发送、接收、关闭全部走 `runtime/net.cpp` 的
//    `thesis_net_*` 原语（真网络传 `nullptr`）。这一层只决定「发什么、怎么读、
//    读到哪算完」，所以客户端与服务端共享同一套真/假分派，`net.cpp` 一行不改。
// 2. **假网络只是输入**（capability-design §5）：`fake_net_response` 把
//    「这个 URL 回这个响应」记进一张进程级表，`net != nullptr` 时只查这张表。
//    没有「看看假网络里现在有什么」的读口，命不命中由返回值判断。
// 3. **错误分得清层**：连不上是 `Connect`，URL 不认是 `BadUrl`，连上了但回答
//    读不懂是 `BadResponse`，超过 8 MiB 是 `TooLarge`，`https` 是 `Tls`。
//    分不清层的话，调用方只能把「我拼错了 URL」和「服务器挂了」当成同一件事。
//
// `Timeout` 不会从这里返回：6.2 的阻塞 IO 不可设超时（net-design §8）。
// 变体留着占位，真行为等 6.1 的取消 API。

#include "http.h"
#include "http_pool.h"

#include <cstdint>
#include <chrono>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "bytes.h"
#include "memory.h"
#include "net.h"
#include "tls.h"

namespace {

// ---- 原因码（与 http.h 文件头和 HttpError 的变体顺序一致）----

enum : int64_t {
  kHttpConnect = 0,
  kHttpTls = 1,
  kHttpTimeout = 2,
  kHttpTooLarge = 3,
  kHttpBadUrl = 4,
  kHttpBadResponse = 5,
};

constexpr int64_t kHttpOk = -1;

// ---- 借来的 Text / 新建的 Text ----

std::string borrowedText(const void *text) noexcept {
  if (text == nullptr) return {};
  return std::string(thesis_text_data(text),
                     static_cast<size_t>(thesis_text_byte_length(text)));
}

void *ownedText(const std::string &text) noexcept {
  return thesis_text_from_utf8(text.data(), static_cast<int64_t>(text.size()));
}

/// `NetError` 原因码 → 一句中文。原因由函数名 + 变体说清，这里只补「为什么」，
/// 所以是一句短话而不是错误码表（specs/net-design.md §3 的粒度）。
const char *netErrorText(int64_t code) noexcept {
  switch (code) {
    case 0: return "绑定失败";
    case 1: return "连不上主机";
    case 2: return "解析不了主机名";
    case 3: return "接受连接失败";
    case 4: return "发送失败";
    case 5: return "接收失败";
    case 6: return "对端关了连接";
    case 7: return "句柄无效";
    case 8: return "没有权限";
    case 9: return "被取消";
    default: return "未知的网络错误";
  }
}

// ---- 假网络的预置响应表 ----

struct FakeResponse {
  int64_t status = 0;
  std::vector<std::string> headers;  ///< 头列表的字节快照（命中时重建 `List<Text>`）。
  std::string body;                  ///< 正文的字节快照。
};

/// 进程级表：`net` 句柄 → （URL → 预置响应）。
///
/// 为什么不放进 `net.cpp` 的 `FakeNetwork`：那是「排进来的连接」，这里是
/// 「客户端方向的回答」，用途与寿命都不同；而且 `net.cpp` 是 6.2 已交付的代码，
/// 为一个新内建去改它会让服务端的证据失效。代价是这张表不单独回收（和句柄
/// arena 同一条已知边界：语言还没有析构）。
///
/// **表里存的是字节快照，不是托管对象**：预置时把 URL / 头 / 正文各拷一份
/// `std::string`，命中时按调用方给的堆类型重新建值。这样这张进程级表不持有
/// 任何引用计数（否则 `thesis test --leak-check` 会把每条用 `fake_net_response`
/// 的 example 记成不平衡——预置数据不是 example 的临时值，它活到进程退出）。
std::map<const void *, std::map<std::string, FakeResponse>> &fakeResponses() {
  static std::map<const void *, std::map<std::string, FakeResponse>> table;
  return table;
}

/// 按给定的动态堆类型建一个 `List<Text>`（元素各持有一份引用）。
/// 和 `thesis_text_lines` 的建法一致：逐个抬高 count，异常路径上 visitor 也看得见。
void *ownedTextList(const std::vector<std::string> &items, uint32_t heapType) noexcept {
  void *list = thesis_list_alloc(heapType, static_cast<int64_t>(items.size()),
                                 static_cast<int64_t>(sizeof(void *)));
  auto *payload = static_cast<ThesisListPayload *>(list);
  auto **slots =
      reinterpret_cast<void **>(static_cast<char *>(list) + sizeof(ThesisListPayload));
  for (size_t i = 0; i < items.size(); ++i) {
    slots[i] = ownedText(items[i]);
    payload->count = static_cast<int64_t>(i + 1);
  }
  return list;
}

/// TLS 原因码 → 一句中文（与 `runtime/tls.h` 的 0..6 同序）。
const char *tlsErrorText(int64_t code) noexcept {
  switch (code) {
    case 0: return "TLS 握手失败";
    case 1: return "证书校验失败（链或主机名不通过）";
    case 2: return "TLS 发送失败";
    case 3: return "TLS 接收失败";
    case 4: return "TLS 连接已关闭";
    case 5: return "本平台没有 TLS 实现";
    case 6: return "TLS 内存不足";
    default: return "未知的 TLS 错误";
  }
}

/// 连接句柄的 RAII 守卫：`net_close` / `tls_close` 都是幂等的，所以每条出口
/// 路径都能关。`tls` 非空时由它拥有底层 TCP（`thesis_tls_close` 会一并关掉）。
struct TransportGuard {
  void *net = nullptr;
  void *tls = nullptr;
  ~TransportGuard() {
    if (tls != nullptr)
      thesis_tls_close(tls);
    else if (net != nullptr)
      thesis_net_close_raw(nullptr, net);
  }
};

}  // namespace

namespace thesis_http {

namespace {

constexpr size_t kNpos = std::string::npos;

bool isDigit(char c) noexcept { return c >= '0' && c <= '9'; }

std::string trim(const std::string &text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) ++begin;
  while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) --end;
  return text.substr(begin, end - begin);
}

/// 十六进制块长度。非法返回 -1；超过 15 位也按非法处理（8 MiB 上限让真正的
/// 长度远小于这个数，超了只可能是对端在乱写）。
int64_t parseHex(const std::string &text) {
  if (text.empty() || text.size() > 15) return -1;
  int64_t value = 0;
  for (const char c : text) {
    int64_t digit = -1;
    if (c >= '0' && c <= '9') digit = c - '0';
    else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
    if (digit < 0) return -1;
    value = value * 16 + digit;
  }
  return value;
}

}  // namespace

std::string asciiLower(std::string text) {
  for (char &c : text)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return text;
}

UrlResult parseUrl(const std::string &url) {
  UrlResult result;
  result.outcome = UrlOutcome::Bad;

  if (url.empty()) {
    result.cause = "URL 是空串";
    return result;
  }
  // 空白和控制字符一律不认：它们会被写进请求行，而请求行是按空格分词的。
  for (const char c : url) {
    const unsigned char byte = static_cast<unsigned char>(c);
    if (byte <= 0x20 || byte == 0x7f) {
      result.cause = "URL 里有空白或控制字符";
      return result;
    }
  }

  const size_t schemeEnd = url.find("://");
  if (schemeEnd == kNpos) {
    result.cause = "URL 没有 http:// 前缀（只支持 http）";
    return result;
  }
  const std::string scheme = asciiLower(url.substr(0, schemeEnd));
  const bool tls = scheme == "https";
  if (!tls && scheme != "http") {
    result.cause = "只支持 http:// 或 https://，不认识 " + scheme + "://";
    return result;
  }

  const size_t cursor = schemeEnd + 3;
  // authority 到第一个 `/`、`?` 或 `#` 为止。
  const size_t authorityEnd = url.find_first_of("/?#", cursor);
  const std::string authority =
      url.substr(cursor, authorityEnd == kNpos ? kNpos : authorityEnd - cursor);
  if (authority.empty()) {
    result.cause = "URL 里没有主机名";
    return result;
  }
  if (authority.find('@') != kNpos) {
    result.cause = "不支持带用户名/口令的 URL";
    return result;
  }

  std::string host = authority;
  int64_t port = tls ? 443 : 80;
  const size_t colon = authority.rfind(':');
  if (colon != kNpos) {
    host = authority.substr(0, colon);
    const std::string digits = authority.substr(colon + 1);
    if (digits.empty() || digits.size() > 5) {
      result.cause = "端口不是 1..65535 的数字";
      return result;
    }
    for (const char c : digits) {
      if (!isDigit(c)) {
        result.cause = "端口不是 1..65535 的数字";
        return result;
      }
    }
    port = 0;
    for (const char c : digits) port = port * 10 + (c - '0');
    if (port < 1 || port > 65535) {
      result.cause = "端口不是 1..65535 的数字";
      return result;
    }
  }
  if (host.empty()) {
    result.cause = "URL 里没有主机名";
    return result;
  }
  // IPv6 字面量 `[::1]` 不支持：`net_connect` 走的是 IPv4 的 getaddrinfo，
  // 把方括号当主机名发过去只会得到 ResolveFailed，不如在这里说清。
  if (host.find(':') != kNpos || host.find('[') != kNpos || host.find(']') != kNpos) {
    result.cause = "不支持 IPv6 字面量";
    return result;
  }

  // 请求目标：路径 + 查询串；`#片段` 不进请求行（它只对浏览器有意义）。
  std::string target = authorityEnd == kNpos ? std::string("/") : url.substr(authorityEnd);
  const size_t fragment = target.find('#');
  if (fragment != kNpos) target = target.substr(0, fragment);
  if (target.empty()) target = "/";
  else if (target[0] != '/') target = "/" + target;  // `http://h?q=1` → `/?q=1`

  result.outcome = UrlOutcome::Ok;
  result.url.host = host;
  result.url.port = port;
  result.url.target = target;
  result.url.tls = tls;
  return result;
}

std::string buildRequest(const Url &url, bool post, const std::string &body,
                         const std::string &contentType, bool keepAlive) {
  std::string request;
  request += post ? "POST " : "GET ";
  request += url.target;
  request += " HTTP/1.1\r\nHost: ";
  request += url.host;
  if (url.port != (url.tls ? 443 : 80)) {
    request += ":";
    request += std::to_string(url.port);
  }
  request += "\r\nAccept: */*\r\n";
  if (post) {
    request += "Content-Type: ";
    request += contentType.empty() ? std::string("application/octet-stream") : contentType;
    request += "\r\nContent-Length: ";
    request += std::to_string(body.size());
    request += "\r\n";
  }
  // 一次请求一个连接：`Connection: close` 让「读到对端关闭为止」这条终止条件
  // 对没有 `Content-Length` 的响应也成立（net-design §8 不做 keep-alive）。
  request += keepAlive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
  if (post) request += body;
  return request;
}

ResponseParser::ResponseParser(int64_t limit)
    : limit_(limit > 0 ? limit : kMaxResponseBytes) {}

ResponseOutcome ResponseParser::fail(ResponseOutcome outcome, std::string cause) {
  cause_ = std::move(cause);
  state_ = State::Failed;
  reusable_ = false;
  failure_ = outcome;
  return outcome;
}

ResponseOutcome ResponseParser::feed(const char *data, int64_t size) {
  if (state_ == State::Failed) return failure_;
  if (state_ == State::Done) return size == 0 ? ResponseOutcome::Done
      : fail(ResponseOutcome::Bad, "完整响应之后还有字节");
  if (size < 0) return fail(ResponseOutcome::Bad, "收到负长度的数据");
  if (size > 0 && data == nullptr) return fail(ResponseOutcome::Bad, "收到空指针");
  if (size > limit_ - received_) {
    return fail(ResponseOutcome::TooLarge, "响应超过上限");
  }
  buffer_.append(data, static_cast<size_t>(size));
  received_ += size;
  return advance();
}

ResponseOutcome ResponseParser::finish() {
  switch (state_) {
    case State::Done:
      return ResponseOutcome::Done;
    case State::Failed:
      return failure_;
    case State::UntilClose:
      // 没有 `Content-Length` 也没有 chunked：对端关写端就是正文的结束。
      response_.body.assign(buffer_, cursor_);
      state_ = State::Done;
      return ResponseOutcome::Done;
    case State::Head:
      return fail(ResponseOutcome::Bad, "对端在响应头收完之前就关了连接");
    case State::Fixed:
      return fail(ResponseOutcome::Bad, "Content-Length 还没走完对端就关了连接");
    case State::ChunkSize:
    case State::ChunkData:
    case State::ChunkTrail:
      return fail(ResponseOutcome::Bad, "分块响应没收完对端就关了连接");
  }
  return fail(ResponseOutcome::Bad, "响应状态不明");
}

ResponseOutcome ResponseParser::advance() {
  for (;;) {
    switch (state_) {
      case State::Head: {
        const size_t found = buffer_.find("\r\n\r\n", headFrom_);
        if (found == kNpos) {
          // 下一个分隔符可能跨在两段之间，所以回退三个字节再找。
          headFrom_ = buffer_.size() >= 3 ? buffer_.size() - 3 : 0;
          return ResponseOutcome::More;
        }
        if (!parseHead(found)) return ResponseOutcome::Bad;
        continue;
      }
      case State::Fixed: {
        const int64_t available = static_cast<int64_t>(buffer_.size() - cursor_);
        if (available < remaining_) return ResponseOutcome::More;
        response_.body.assign(buffer_, cursor_, static_cast<size_t>(remaining_));
        cursor_ += static_cast<size_t>(remaining_);
        if (cursor_ != buffer_.size()) return fail(ResponseOutcome::Bad, "Content-Length 之后还有字节");
        state_ = State::Done;
        return ResponseOutcome::Done;
      }
      case State::UntilClose:
        // 正文到 `finish()` 才定型；在那之前只等着继续收。
        return ResponseOutcome::More;
      case State::ChunkSize: {
        const size_t lineEnd = buffer_.find("\r\n", cursor_);
        if (lineEnd == kNpos) return ResponseOutcome::More;
        std::string line = buffer_.substr(cursor_, lineEnd - cursor_);
        cursor_ = lineEnd + 2;
        const size_t extension = line.find(';');  // 块扩展 `;name=value`：忽略
        if (extension != kNpos) line = line.substr(0, extension);
        const int64_t size = parseHex(trim(line));
        if (size < 0) return fail(ResponseOutcome::Bad, "分块长度不是十六进制数");
        if (size == 0) {
          state_ = State::ChunkTrail;
          continue;
        }
        remaining_ = size;
        state_ = State::ChunkData;
        continue;
      }
      case State::ChunkData: {
        const int64_t available = static_cast<int64_t>(buffer_.size() - cursor_);
        if (available < remaining_ + 2) return ResponseOutcome::More;
        if (buffer_.compare(cursor_ + static_cast<size_t>(remaining_), 2, "\r\n") != 0)
          return fail(ResponseOutcome::Bad, "分块正文之后缺 CRLF");
        response_.body.append(buffer_, cursor_, static_cast<size_t>(remaining_));
        cursor_ += static_cast<size_t>(remaining_) + 2;  // 数据 + 结尾的 CRLF
        remaining_ = 0;
        state_ = State::ChunkSize;
        continue;
      }
      case State::ChunkTrail: {
        // 0 块之后是可选的 trailer 头，最后一定是一个空行。trailer 丢弃：
        // `HttpResponse.headers` 只装状态行之后、空行之前的那些头。
        const size_t trailerStart = cursor_;
        const size_t lineEnd = buffer_.find("\r\n", cursor_);
        if (lineEnd == kNpos) return ResponseOutcome::More;
        const bool empty = lineEnd == cursor_;
        cursor_ = lineEnd + 2;
        if (empty) {
          if (cursor_ != buffer_.size()) return fail(ResponseOutcome::Bad, "分块响应结束之后还有字节");
          state_ = State::Done;
          return ResponseOutcome::Done;
        }
        const auto trailer = buffer_.substr(trailerStart, lineEnd - trailerStart);
        const auto colon = trailer.find(':');
        if (colon == kNpos || colon == 0 || trailer.front() == ' ' || trailer.front() == '\t')
          return fail(ResponseOutcome::Bad, "非法 trailer 字段");
        const auto name = asciiLower(trailer.substr(0, colon));
        if (name == "content-length" || name == "transfer-encoding" || name == "connection")
          return fail(ResponseOutcome::Bad, "trailer 不能改变消息边界");
        continue;
      }
      case State::Done:
        return ResponseOutcome::Done;
      case State::Failed:
        return failure_;
    }
  }
}

bool ResponseParser::parseHead(size_t headEnd) {
  const std::string head = buffer_.substr(0, headEnd);
  std::vector<std::string> lines;
  size_t start = 0;
  for (;;) {
    const size_t lineEnd = head.find("\r\n", start);
    if (lineEnd == kNpos) {
      lines.push_back(head.substr(start));
      break;
    }
    lines.push_back(head.substr(start, lineEnd - start));
    start = lineEnd + 2;
    if (start > head.size()) break;
  }
  if (lines.empty() || lines.front().empty()) {
    fail(ResponseOutcome::Bad, "响应没有状态行");
    return false;
  }

  // 状态行：`HTTP/1.<digit> <三位状态码> [原因短语]`。
  const std::string &statusLine = lines.front();
  if (statusLine.size() < 12 || statusLine.compare(0, 7, "HTTP/1.") != 0 ||
      !isDigit(statusLine[7]) || statusLine[8] != ' ' || !isDigit(statusLine[9]) ||
      !isDigit(statusLine[10]) || !isDigit(statusLine[11])) {
    fail(ResponseOutcome::Bad, "状态行不是「HTTP/1.x 三位状态码」：" + statusLine);
    return false;
  }
  response_.status = (statusLine[9] - '0') * 100 + (statusLine[10] - '0') * 10 +
                     (statusLine[11] - '0');

  bool chunked = false;
  bool hasTransfer = false;
  bool connectionClose = statusLine[7] != '1';
  bool hasLength = false;
  int64_t length = 0;
  for (size_t i = 1; i < lines.size(); ++i) {
    const std::string &line = lines[i];
    if (line.empty()) continue;  // 收尾的空行：宽容处理，不当作错
    const size_t colon = line.find(':');
    if (colon == kNpos || colon == 0) {
      fail(ResponseOutcome::Bad, "响应头不是「Name: value」形状：" + line);
      return false;
    }
    const std::string name = line.substr(0, colon);
    static const std::string token = "!#$%&'*+-.^_`|~";
    for (unsigned char c : name)
      if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || token.find(static_cast<char>(c)) != std::string::npos)) {
        fail(ResponseOutcome::Bad, "响应头名含非法字符"); return false;
      }
    const std::string value = trim(line.substr(colon + 1));
    // 头名大小写不敏感（RFC 7230 §3.2），但装进 `headers` 的是服务端写的那份。
    response_.headers.push_back(name + ": " + value);
    const std::string lower = asciiLower(name);
    for (unsigned char c : value)
      if ((c < 32 && c != '\t') || c == 127) { fail(ResponseOutcome::Bad, "响应头值含控制字符"); return false; }
    if (lower == "transfer-encoding") {
      if (hasTransfer || asciiLower(value) != "chunked") {
        fail(ResponseOutcome::Bad, "只接受唯一 chunked Transfer-Encoding"); return false;
      }
      hasTransfer = chunked = true;
    } else if (lower == "connection") {
      size_t position = 0;
      while (position < value.size()) {
        const auto end = value.find(',', position);
        const auto item = asciiLower(trim(value.substr(position, end - position)));
        if (item == "close") connectionClose = true;
        if (end == kNpos) break;
        position = end + 1;
      }
    } else if (lower == "content-length") {
      if (value.empty()) {
        fail(ResponseOutcome::Bad, "Content-Length 是空的");
        return false;
      }
      int64_t parsed = 0;
      for (const char c : value) {
        if (!isDigit(c)) {
          fail(ResponseOutcome::Bad, "Content-Length 不是数字：" + value);
          return false;
        }
        // 上限之内不会到这个量级；这里只是别让 parse 溢出成负数。
        if (parsed > (kMaxResponseBytes * 16) / 10) {
          fail(ResponseOutcome::Bad, "Content-Length 大得离谱：" + value);
          return false;
        }
        parsed = parsed * 10 + (c - '0');
      }
      if (hasLength && parsed != length) {
        fail(ResponseOutcome::Bad, "两个不一样的 Content-Length");
        return false;
      }
      hasLength = true;
      length = parsed;
    }
  }

  cursor_ = headEnd + 4;
  if (chunked && hasLength) { fail(ResponseOutcome::Bad, "Transfer-Encoding 与 Content-Length 冲突"); return false; }
  if (response_.status >= 100 && response_.status < 200) {
    if (response_.status == 101 || chunked || hasLength || ++informational_ > 16) {
      fail(ResponseOutcome::Bad, "不支持升级或非法临时响应"); return false;
    }
    buffer_.erase(0, cursor_);
    cursor_ = headFrom_ = 0;
    response_ = {};
    state_ = State::Head;
    return true;
  }
  reusable_ = !connectionClose && (chunked || hasLength || response_.status == 204 || response_.status == 304);
  if (response_.status == 204 || response_.status == 304) {
    if (chunked || (response_.status == 204 && hasLength && length != 0)) {
      fail(ResponseOutcome::Bad, "无正文响应含非法消息长度"); return false;
    }
    remaining_ = 0;
    state_ = State::Fixed;
  } else
  if (chunked) {
    // 两者同时出现时以 Transfer-Encoding 为准（RFC 7230 §3.3.3）。
    state_ = State::ChunkSize;
  } else if (hasLength) {
    remaining_ = length;
    state_ = State::Fixed;
  } else {
    state_ = State::UntilClose;
  }
  headFrom_ = 0;
  return true;
}

ResponseOutcome parseResponse(const std::string &raw, int64_t limit, Response *out,
                              std::string *cause) {
  ResponseParser parser(limit);
  ResponseOutcome outcome = parser.feed(raw.data(), static_cast<int64_t>(raw.size()));
  if (outcome == ResponseOutcome::More) outcome = parser.finish();
  if (outcome == ResponseOutcome::Done && out != nullptr) *out = parser.response();
  if (cause != nullptr) *cause = parser.cause();
  return outcome;
}

}  // namespace thesis_http

extern "C" {

void *thesis_fake_net_response_put(void *net, const void *url, int64_t status,
                                   void *headers, const void *body) noexcept {
  // 真网络（nullptr）上没有「预置响应」这回事：原样返回，调用方拿到的还是真网络。
  if (net == nullptr) return net;
  FakeResponse entry;
  entry.status = status;
  entry.body = borrowedText(body);
  if (headers != nullptr) {
    // 头列表的布局是运行期的公开约定（`ThesisListPayload` + 指针槽），
    // 和 `thesis_text_lines` / `thesis_fs_list_raw` 建出来的那份一模一样。
    const auto *payload = static_cast<const ThesisListPayload *>(headers);
    const auto *slots = reinterpret_cast<void *const *>(
        static_cast<const char *>(headers) + sizeof(ThesisListPayload));
    for (int64_t i = 0; i < payload->count; ++i)
      entry.headers.push_back(borrowedText(slots[i]));
  }
  fakeResponses()[net][borrowedText(url)] = std::move(entry);
  return net;
}

static int64_t requestImpl(void *net, const void *urlText, const void *bodyText,
                                const void *contentTypeText, uint32_t headersHeapType,
                                int64_t *outStatus, void **outHeaders, void **outBody,
                                void **outText1, void **outText2,
                                int64_t *outNumber, bool allowRetry,
                                std::chrono::steady_clock::time_point deadline) {
  // 出口参数先全部归零：失败支不该让发射器读到上一次的残值。
  if (outStatus != nullptr) *outStatus = 0;
  if (outHeaders != nullptr) *outHeaders = nullptr;
  if (outBody != nullptr) *outBody = nullptr;
  if (outText1 != nullptr) *outText1 = nullptr;
  if (outText2 != nullptr) *outText2 = nullptr;
  if (outNumber != nullptr) *outNumber = 0;

  const std::string url = borrowedText(urlText);
  const bool post = bodyText != nullptr;

  // ---- 假网络：预置响应表是唯一的数据来源 ----
  if (net != nullptr) {
    auto netEntry = fakeResponses().find(net);
    if (netEntry != fakeResponses().end()) {
      auto found = netEntry->second.find(url);
      if (found != netEntry->second.end()) {
        if (outStatus != nullptr) *outStatus = found->second.status;
        if (outHeaders != nullptr) *outHeaders = ownedTextList(found->second.headers, headersHeapType);
        if (outBody != nullptr) *outBody = ownedText(found->second.body);
        return kHttpOk;
      }
    }
    // 未命中：假网络没有套接字可连，按 `Connect` 报（和「连不上」是同一层）。
    const thesis_http::UrlResult parsed = thesis_http::parseUrl(url);
    if (outText1 != nullptr)
      *outText1 = ownedText(parsed.outcome == thesis_http::UrlOutcome::Ok ? parsed.url.host
                                                                         : url);
    if (outText2 != nullptr) *outText2 = ownedText("假网络里没有这个 URL 的预置响应");
    return kHttpConnect;
  }

  // ---- 真网络 ----
  const thesis_http::UrlResult parsed = thesis_http::parseUrl(url);
  if (parsed.outcome == thesis_http::UrlOutcome::Bad) {
    if (outText1 != nullptr) *outText1 = ownedText(url);
    return kHttpBadUrl;
  }

  const thesis_http::Url &target = parsed.url;
  auto timeout = [&]() {
    if (outText1) *outText1 = ownedText(url);
    if (outNumber) *outNumber = 30000;
    return kHttpTimeout;
  };
  auto remainingMillis = [&]() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
  };
  if (remainingMillis() <= 0) return timeout();
  int64_t code = kHttpOk;
  thesis_http::ConnectionLease guard(target, code, remainingMillis());
  void *connection = guard.net();
  void *tlsConnection = guard.tls();
  if (!guard.valid()) {
    if (remainingMillis() <= 0) return timeout();
    if (outText1) *outText1 = ownedText(target.host);
    if (outText2) *outText2 = ownedText(code == -2 ? "连接池达到上限" :
                                      target.tls ? tlsErrorText(code) : netErrorText(code));
    if (code == -2) return kHttpConnect;
    return target.tls ? kHttpTls : kHttpConnect;
  }
  if (remainingMillis() <= 0) return timeout();
  if (connection) thesis_net_set_deadline_ms(connection, remainingMillis());
  if (tlsConnection) thesis_tls_set_deadline_ms(tlsConnection, remainingMillis());

  if (bodyText && thesis_text_byte_length(bodyText) > thesis_http::kMaxResponseBytes) {
    if (outText1) *outText1 = ownedText(url);
    if (outNumber) *outNumber = thesis_http::kMaxResponseBytes;
    return kHttpTooLarge;
  }
  const std::string body = post ? borrowedText(bodyText) : std::string();
  const std::string contentType =
      contentTypeText == nullptr ? std::string() : borrowedText(contentTypeText);
  if (contentType.find_first_of("\r\n") != std::string::npos) {
    if (outText1) *outText1 = ownedText(url);
    if (outText2) *outText2 = ownedText("Content-Type 含换行");
    return kHttpBadResponse;
  }
  const std::string request = thesis_http::buildRequest(target, post, body, contentType, true);
  auto retry = [&]() {
    guard.discard();
    return requestImpl(net, urlText, bodyText, contentTypeText, headersHeapType,
                        outStatus, outHeaders, outBody, outText1, outText2, outNumber, false, deadline);
  };
  const bool retryPermitted = allowRetry && !post && guard.reused();

  code = kHttpOk;
  int64_t sent = 0;
  if (tlsConnection != nullptr) {
    sent = thesis_tls_send(tlsConnection, request.data(), static_cast<int64_t>(request.size()),
                           &code);
    if (sent < 0) {
      if (remainingMillis() <= 0) return timeout();
      if (retryPermitted) return retry();
      if (outText1 != nullptr) *outText1 = ownedText(url);
      if (outText2 != nullptr)
        *outText2 = ownedText(std::string("发送请求失败：") + tlsErrorText(code));
      return kHttpBadResponse;
    }
  } else {
    void *requestBytes =
        thesis_bytes_from_raw(request.data(), static_cast<int64_t>(request.size()));
    sent = thesis_net_send_raw(nullptr, connection, requestBytes, &code);
    thesis_release(requestBytes);
    if (sent < 0) {
      if (remainingMillis() <= 0) return timeout();
      if (retryPermitted) return retry();
      if (outText1 != nullptr) *outText1 = ownedText(url);
      if (outText2 != nullptr)
        *outText2 = ownedText(std::string("发送请求失败：") + netErrorText(code));
      return kHttpBadResponse;
    }
  }

  thesis_http::ResponseParser parser(thesis_http::kMaxResponseBytes);
  bool responseStarted = false;
  for (;;) {
    code = kHttpOk;
    void *chunk = tlsConnection != nullptr
                      ? thesis_tls_recv(tlsConnection, thesis_http::kRecvChunkBytes, &code)
                      : thesis_net_recv_raw(nullptr, connection,
                                            thesis_http::kRecvChunkBytes, &code);
    if (chunk == nullptr) {
      if (remainingMillis() <= 0) return timeout();
      if (retryPermitted && !responseStarted) return retry();
      if (outText1 != nullptr) *outText1 = ownedText(url);
      if (outText2 != nullptr)
        *outText2 = ownedText(std::string("接收响应失败：") +
                              (tlsConnection != nullptr ? tlsErrorText(code) : netErrorText(code)));
      return kHttpBadResponse;
    }
    const char *data = thesis_bytes_data(chunk);
    const int64_t size = thesis_bytes_length(chunk);
    if (remainingMillis() <= 0) { thesis_release(chunk); return timeout(); }
    responseStarted |= size > 0;
    thesis_http::ResponseOutcome outcome = parser.feed(data, size);
    thesis_release(chunk);
    // `net_recv` 读到 0 字节 = 对端关了写端（不是错误），此时让解析器收尾。
    if (outcome == thesis_http::ResponseOutcome::More && size == 0) outcome = parser.finish();
    if (outcome == thesis_http::ResponseOutcome::Done) break;
    if (outcome == thesis_http::ResponseOutcome::TooLarge) {
      if (outText1 != nullptr) *outText1 = ownedText(url);
      if (outNumber != nullptr) *outNumber = thesis_http::kMaxResponseBytes;
      return kHttpTooLarge;
    }
    if (outcome == thesis_http::ResponseOutcome::Bad) {
      if (retryPermitted && !responseStarted) return retry();
      if (outText1 != nullptr) *outText1 = ownedText(url);
      if (outText2 != nullptr) *outText2 = ownedText(parser.cause());
      return kHttpBadResponse;
    }
  }

  const thesis_http::Response &response = parser.response();
  if (outStatus != nullptr) *outStatus = response.status;
  if (outHeaders != nullptr) *outHeaders = ownedTextList(response.headers, headersHeapType);
  if (outBody != nullptr) *outBody = ownedText(response.body);
  guard.reuse(parser.reusable());
  return kHttpOk;
}

int64_t thesis_http_request_raw(void *net, const void *url, const void *body,
                                const void *contentType, uint32_t heap,
                                int64_t *status, void **headers, void **responseBody,
                                void **text1, void **text2, int64_t *number) noexcept {
  try {
    return requestImpl(net, url, body, contentType, heap, status, headers,
                        responseBody, text1, text2, number, true,
                        std::chrono::steady_clock::now() + std::chrono::seconds(30));
  } catch (...) {
    if (headers && *headers) { thesis_release(*headers); *headers = nullptr; }
    if (responseBody && *responseBody) { thesis_release(*responseBody); *responseBody = nullptr; }
    if (text1 && *text1) { thesis_release(*text1); *text1 = nullptr; }
    if (text2 && *text2) { thesis_release(*text2); *text2 = nullptr; }
    if (status) *status = 0;
    if (number) *number = 0;
    return kHttpBadResponse;
  }
}

}  // extern "C"
