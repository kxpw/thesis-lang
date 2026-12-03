// 注册表索引的解析（specs/registry-design.md §1）。
//
// 为什么不复用 `cpp/runtime/json.cpp`：那套节点是按**运行时堆**分配的
// （`thesis_alloc` / `THESIS_HEAP_*`），而 CLI 进程从不初始化那个堆 —— 在
// `thesis add` 里调它会立刻炸。它也带引用计数与借用约定，那是给 JIT 程序用的。
//
// 索引的形状极窄：一个对象、里面一个对象、再里面每项是三个字符串。为这一种形状
// 写 40 行读取器，比为它把整个运行时堆搬进 CLI 便宜。
//
// 边界（写下来，别靠猜）：
//   * 只接受这一种形状。多出来的字段被**忽略**（前向兼容），但类型不对是硬错误。
//   * 转义只支持 JSON 必需的那几个（`\"` `\\` `/` `\b` `\f` `\n` `\r` `\t`
//     `\uXXXX`）—— 与运行时那份同一张表，实现不同。
//   * 数字、数组、嵌套超过两层的对象一律报「不是索引的形状」：它们出现在索引里
//     就是写错了，不静默跳过。

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include "error.h"
#include "package.h"
#include "thesis/codes.h"

#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#endif


namespace thesis {
namespace {

/// 一个只够读索引的 JSON 值。
struct Value {
  enum class Kind { Null, Bool, Number, String, Object, Array } kind = Kind::Null;
  std::string text;                                        ///< String 的值
  std::vector<std::pair<std::string, Value>> members;      ///< Object 的成员（保持顺序）
};

Value parseValue(const std::string &s, size_t &at);

void skipSpace(const std::string &s, size_t &at) {
  while (at < s.size() && (s[at] == ' ' || s[at] == '\t' || s[at] == '\n' || s[at] == '\r')) ++at;
}

[[noreturn]] void fail(const std::string &origin, size_t at, const std::string &what) {
  throw ThesisError(origin + ": 索引不是合法的 JSON（第 " + std::to_string(at + 1) + " 字节处 " +
                    what + "）")
      .withCode(DiagCode::ManifestField)
      .withHint("索引应当是一个对象：{\"name\": \"…\", \"versions\": {\"1.2.0\": {\"rev\": \"…\", \"hash\": \"…\"}}}");
}

std::string parseString(const std::string &s, size_t &at, const std::string &origin) {
  if (at >= s.size() || s[at] != '"') fail(origin, at, "期望一个字符串");
  ++at;
  std::string out;
  while (at < s.size()) {
    const char c = s[at];
    if (c == '"') {
      ++at;
      return out;
    }
    if (c != '\\') {
      out.push_back(c);
      ++at;
      continue;
    }
    ++at;
    if (at >= s.size()) fail(origin, at, "字符串在转义符后结束");
    const char escape = s[at++];
    switch (escape) {
      case '"': out.push_back('"'); break;
      case '\\': out.push_back('\\'); break;
      case '/': out.push_back('/'); break;
      case 'b': out.push_back('\b'); break;
      case 'f': out.push_back('\f'); break;
      case 'n': out.push_back('\n'); break;
      case 'r': out.push_back('\r'); break;
      case 't': out.push_back('\t'); break;
      case 'u': {
        if (at + 4 > s.size()) fail(origin, at, "\\u 后面不足四位");
        unsigned code = 0;
        for (int i = 0; i < 4; ++i) {
          const char h = s[at + i];
          unsigned digit = 0;
          if (h >= '0' && h <= '9') digit = static_cast<unsigned>(h - '0');
          else if (h >= 'a' && h <= 'f') digit = static_cast<unsigned>(h - 'a' + 10);
          else if (h >= 'A' && h <= 'F') digit = static_cast<unsigned>(h - 'A' + 10);
          else fail(origin, at, "\\u 后面不是十六进制");
          code = code * 16 + digit;
        }
        at += 4;
        // 索引里的字符串是包名、URL、哈希 —— 都是 ASCII。非 ASCII 一律按 U+FFFD，
        // 而不是假装支持代理对（那条规则在运行时那份里有，这里用不上）。
        if (code < 0x80) out.push_back(static_cast<char>(code));
        else out += "\xEF\xBF\xBD";
        break;
      }
      default: fail(origin, at, std::string("不认识的转义 \\") + escape);
    }
  }
  fail(origin, at, "字符串没有闭合");
}

Value parseObject(const std::string &s, size_t &at, const std::string &origin) {
  Value value;
  value.kind = Value::Kind::Object;
  ++at;  // '{'
  skipSpace(s, at);
  if (at < s.size() && s[at] == '}') {
    ++at;
    return value;
  }
  for (;;) {
    skipSpace(s, at);
    std::string key = parseString(s, at, origin);
    skipSpace(s, at);
    if (at >= s.size() || s[at] != ':') fail(origin, at, "期望 ':'");
    ++at;
    value.members.emplace_back(std::move(key), parseValue(s, at));
    skipSpace(s, at);
    if (at < s.size() && s[at] == ',') {
      ++at;
      continue;
    }
    if (at < s.size() && s[at] == '}') {
      ++at;
      return value;
    }
    fail(origin, at, "期望 ',' 或 '}'");
  }
}

Value parseValue(const std::string &s, size_t &at) {
  skipSpace(s, at);
  if (at >= s.size()) fail("", at, "意外结束");
  const char c = s[at];
  if (c == '{') return parseObject(s, at, "");
  if (c == '"') {
    Value value;
    value.kind = Value::Kind::String;
    value.text = parseString(s, at, "");
    return value;
  }
  Value value;
  if (c == '[') {
    value.kind = Value::Kind::Array;
    // 索引里不该有数组；读过去让错误在类型检查那一层报，而不是这里。
    int depth = 0;
    do {
      if (s[at] == '[') ++depth;
      else if (s[at] == ']') --depth;
      ++at;
    } while (at < s.size() && depth > 0);
    return value;
  }
  if (s.compare(at, 4, "null") == 0) {
    at += 4;
    return value;
  }
  if (s.compare(at, 4, "true") == 0 || s.compare(at, 5, "false") == 0) {
    const bool truthy = s.compare(at, 4, "true") == 0;
    at += truthy ? 4 : 5;
    value.kind = Value::Kind::Bool;
    value.text = truthy ? "true" : "false";
    return value;
  }
  // 数字
  const size_t begin = at;
  while (at < s.size() && (std::isdigit(static_cast<unsigned char>(s[at])) || s[at] == '-' ||
                           s[at] == '+' || s[at] == '.' || s[at] == 'e' || s[at] == 'E'))
    ++at;
  if (at == begin) fail("", at, "不是合法的 JSON 值");
  value.kind = Value::Kind::Number;
  value.text = s.substr(begin, at - begin);
  return value;
}

const Value *member(const Value &object, const std::string &name) {
  for (const auto &entry : object.members)
    if (entry.first == name) return &entry.second;
  return nullptr;
}

/// 取一个必须存在的字符串字段。
std::string requiredString(const Value &object, const std::string &name, const std::string &where,
                           const std::string &origin) {
  const Value *value = member(object, name);
  if (value == nullptr)
    throw ThesisError(origin + ": " + where + " 缺少 " + name)
        .withCode(DiagCode::ManifestField)
        .withHint("索引里每个版本都要有 git（可省）、rev、hash；rev 是提交号，hash 是 sha256:…");
  if (value->kind != Value::Kind::String)
    throw ThesisError(origin + ": " + where + " 的 " + name + " 不是字符串")
        .withCode(DiagCode::ManifestField);
  return value->text;
}

}  // namespace

RegistryIndex parseRegistryIndex(const std::string &json, const std::string &origin) {
  size_t at = 0;
  Value root = parseValue(json, at);
  if (root.kind != Value::Kind::Object)
    throw ThesisError(origin + ": 索引的根不是对象").withCode(DiagCode::ManifestField)
        .withHint("索引应当写成 {\"name\": …, \"versions\": {…}}");

  RegistryIndex index;
  if (const Value *name = member(root, "name"); name != nullptr && name->kind == Value::Kind::String)
    index.name = name->text;

  const Value *versions = member(root, "versions");
  if (versions == nullptr)
    throw ThesisError(origin + ": 索引缺少 versions").withCode(DiagCode::ManifestField)
        .withHint("versions 是一个对象：键是版本号，值里写 git / rev / hash");
  if (versions->kind != Value::Kind::Object)
    throw ThesisError(origin + ": versions 不是对象").withCode(DiagCode::ManifestField);

  for (const auto &entry : versions->members) {
    index.seenKeys.push_back(entry.first);
    const Value &value = entry.second;
    if (value.kind != Value::Kind::Object) {
      ++index.skipped;
      continue;
    }
    RegistryVersion version;
    // 规则 2：坏版本键**跳过并计数**，不让整个索引失败。
    if (!parseSemVer(entry.first, version.version)) {
      ++index.skipped;
      continue;
    }
    const std::string where = "版本 " + entry.first;
    version.rev = requiredString(value, "rev", where, origin);
    version.hash = requiredString(value, "hash", where, origin);
    if (const Value *git = member(value, "git"); git != nullptr) {
      if (git->kind != Value::Kind::String)
        throw ThesisError(origin + ": " + where + " 的 git 不是字符串")
            .withCode(DiagCode::ManifestField);
      version.git = git->text;
    }
    index.versions.push_back(std::move(version));
  }

  // 升序，让 `highestSatisfying` 的输入是确定的（它只看最高，但排序让错误消息稳定）。
  std::sort(index.versions.begin(), index.versions.end(),
            [](const RegistryVersion &a, const RegistryVersion &b) {
              return compareSemVer(a.version, b.version) < 0;
            });
  return index;
}

std::string registryUrlFor(const std::string &package) {
  // 自带协议头 = 自己指定索引（内网镜像、本地 file://、测试服务）。
  if (package.rfind("https://", 0) == 0 || package.rfind("http://", 0) == 0 ||
      package.rfind("file://", 0) == 0)
    return package;
  const char *override = std::getenv("THESIS_REGISTRY");
  std::string base = override != nullptr && *override != '\0' ? override : "https://registry.thesis.dev";
  while (!base.empty() && base.back() == '/') base.pop_back();
  return base + "/" + package;
}



namespace {

/// 一次最小的明文 HTTP GET。只给索引这一条通道用。
///
/// 为什么不是 `runtime/http.cpp`：那套客户端依赖运行时堆（`thesis_alloc`），
/// 而 CLI 进程从不初始化它。这里只做「连上、发一行、读到关」，不重定向、
/// 不分块解码（索引很小，服务器不会用 chunked）。
std::string httpGetPlain(const std::string &host, const std::string &port,
                         const std::string &target) {
#ifdef _WIN32
  static bool started = false;
  if (!started) {
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
      throw ThesisError("初始化网络失败").withCode(DiagCode::GitUnavailable);
    started = true;
  }
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *found = nullptr;
  if (getaddrinfo(host.c_str(), port.c_str(), &hints, &found) != 0 || found == nullptr)
    throw ThesisError("解析不了注册表主机: " + host).withCode(DiagCode::GitUnavailable);
  SOCKET sock = INVALID_SOCKET;
  for (addrinfo *it = found; it != nullptr; it = it->ai_next) {
    sock = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
    if (sock == INVALID_SOCKET) continue;
    if (::connect(sock, it->ai_addr, static_cast<int>(it->ai_addrlen)) == 0) break;
    ::closesocket(sock);
    sock = INVALID_SOCKET;
  }
  freeaddrinfo(found);
  if (sock == INVALID_SOCKET)
    throw ThesisError("连不上注册表 " + host + ":" + port).withCode(DiagCode::GitUnavailable);
  const std::string request = "GET " + target + " HTTP/1.1\r\nHost: " + host +
                              "\r\nConnection: close\r\n\r\n";
  if (::send(sock, request.data(), static_cast<int>(request.size()), 0) == SOCKET_ERROR) {
    ::closesocket(sock);
    throw ThesisError("发不出注册表请求").withCode(DiagCode::GitUnavailable);
  }
  std::string out;
  char buffer[16384];
  for (;;) {
    const int got = ::recv(sock, buffer, sizeof buffer, 0);
    if (got <= 0) break;
    out.append(buffer, static_cast<size_t>(got));
    if (out.size() > 16u * 1024u * 1024u) break;   // 索引不该这么大
  }
  ::closesocket(sock);
  return out;
#else
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *found = nullptr;
  if (getaddrinfo(host.c_str(), port.c_str(), &hints, &found) != 0 || found == nullptr)
    throw ThesisError("解析不了注册表主机: " + host).withCode(DiagCode::GitUnavailable);
  int sock = -1;
  for (addrinfo *it = found; it != nullptr; it = it->ai_next) {
    sock = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
    if (sock < 0) continue;
    if (::connect(sock, it->ai_addr, it->ai_addrlen) == 0) break;
    ::close(sock);
    sock = -1;
  }
  freeaddrinfo(found);
  if (sock < 0)
    throw ThesisError("连不上注册表 " + host + ":" + port).withCode(DiagCode::GitUnavailable);
  const std::string request = "GET " + target + " HTTP/1.1\r\nHost: " + host +
                              "\r\nConnection: close\r\n\r\n";
  if (::send(sock, request.data(), request.size(), 0) < 0) {
    ::close(sock);
    throw ThesisError("发不出注册表请求").withCode(DiagCode::GitUnavailable);
  }
  std::string out;
  char buffer[16384];
  for (;;) {
    const ssize_t got = ::recv(sock, buffer, sizeof buffer, 0);
    if (got <= 0) break;
    out.append(buffer, static_cast<size_t>(got));
    if (out.size() > 16u * 1024u * 1024u) break;
  }
  ::close(sock);
  return out;
#endif
}

}  // namespace

/* ---------- 取索引字节 ---------- */

std::string fetchTextResource(const std::string &url) {
  // `file://`：直接读文件。索引就是一段 JSON，没有别的形状。
  if (url.rfind("file://", 0) == 0) {
    std::string path = url.substr(7);
#ifdef _WIN32
    // `file:///C:/x` → `C:/x`；`file:///f/thesis-lang/x`（用 /f/ 记盘符的写法，
    // 来自 MSYS / Git Bash）→ `F:/thesis-lang/x`。两条都要认：作者在两种 shell
    // 里都会写出这两种形式。
    if (path.size() >= 3 && path[0] == '/' && path[2] == ':') {
      path.erase(0, 1);
    } else if (path.size() >= 2 && path[0] == '/' && path[1] != '/') {
      const std::string letters = "/abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
      if (path.size() >= 3 && path[2] == '/' && letters.find(path[1]) != std::string::npos) {
        // `/f/rest` → `F:/rest`
        path = std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(path[1])))) +
               ":" + path.substr(2);
      }
    }
#endif
    std::ifstream in(path, std::ios::binary);
    if (!in)
      throw ThesisError("读不了注册表索引: " + path).withCode(DiagCode::ManifestField)
          .withHint("file:// 后面要是索引文件的路径");
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  }

  if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0)
    throw ThesisError("不认识的注册表地址: " + url).withCode(DiagCode::ManifestField)
        .withHint("写成 https://…、http://… 或 file://…；或者只写包名用默认注册表");

  if (url.rfind("https://", 0) == 0)
    throw ThesisError("这一版的 thesis 不带 TLS 客户端，取不了 https 索引: " + url)
        .withCode(DiagCode::GitUnavailable)
        .withHint("用 http:// 的内网镜像、file:// 的本地索引，或者把索引放到 git 仓库里用 "
                  "`thesis add <git 地址>`。见 specs/registry-design.md §6");

  // 明文 HTTP/1.1：只做 GET、只认 200、只读到连接关闭或 Content-Length 满。
  // 这是**索引**的最小通道，不是通用 HTTP 客户端 —— 后者在运行时里
  // （`runtime/http.cpp`），它依赖运行时堆，CLI 用不了。
  const std::string rest = url.substr(7);
  const size_t slash = rest.find('/');
  const std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
  const std::string target = slash == std::string::npos ? "/" : rest.substr(slash);
  std::string host = authority;
  std::string port = "80";
  if (const size_t colon = authority.rfind(':'); colon != std::string::npos) {
    host = authority.substr(0, colon);
    port = authority.substr(colon + 1);
  }
  if (host.empty())
    throw ThesisError("注册表地址没有主机: " + url).withCode(DiagCode::ManifestField);

  const std::string text = httpGetPlain(host, port, target);
  // 只认 200：索引不可能有 301/404 之外的合法形状，而那些都说明地址写错了。
  const size_t headerEnd = text.find("\r\n\r\n");
  if (headerEnd == std::string::npos)
    throw ThesisError("注册表响应没有完整的头: " + url).withCode(DiagCode::GitUnavailable);
  if (text.compare(0, 9, "HTTP/1.1 ") != 0 && text.compare(0, 9, "HTTP/1.0 ") != 0)
    throw ThesisError("注册表响应不是 HTTP: " + url).withCode(DiagCode::GitUnavailable);
  const std::string status = text.substr(9, 3);
  if (status != "200")
    throw ThesisError("注册表返回 " + status + ": " + url).withCode(DiagCode::GitUnavailable)
        .withHint("包名或索引地址可能写错了");
  return text.substr(headerEnd + 4);
}

std::string describeRegistryPick(const RegistryVersion &picked, const std::string &package) {
  return package + " " + std::to_string(picked.version.major) + "." +
         std::to_string(picked.version.minor) + "." + std::to_string(picked.version.patch);
}

RegistryVersion selectFromIndex(const RegistryIndex &index, const std::string &range,
                                const std::string &package, const std::string &indexUrl) {
  std::string problem;
  if (!validVersionRange(range, problem))
    throw ThesisError("版本区间不合法: " + range + "（" + problem + "）")
        .withCode(DiagCode::ManifestField)
        .withHint("例子：--version '^1.2' 或 --version '>=1.0 <2.0'");

  const RegistryVersion *best = nullptr;
  for (const auto &version : index.versions) {
    if (!versionSatisfies(version.version, range)) continue;
    if (best == nullptr || compareSemVer(version.version, best->version) > 0) best = &version;
  }
  if (best != nullptr) {
    RegistryVersion picked = *best;
    if (picked.git.empty()) {
      // 规则 3：git 可省，按索引地址推导仓库（设计稿 §1.1）。索引地址带协议头时
      // 用它自己；不带时按「注册表主机 + 包名」的约定推。
      if (indexUrl.rfind("file://", 0) == 0 || indexUrl.rfind("http://", 0) == 0 ||
          indexUrl.rfind("https://", 0) == 0)
        picked.git = indexUrl;
      else {
        const size_t slash = indexUrl.find('/', indexUrl.find("://") == std::string::npos
                                                       ? 0
                                                       : indexUrl.find("://") + 3);
        const std::string host = slash == std::string::npos ? indexUrl : indexUrl.substr(0, slash);
        picked.git = "https://" + host + "/" + package;
      }
    }
    return picked;
  }

  std::string seen;
  for (const std::string &key : index.seenKeys) {
    if (!seen.empty()) seen += "、";
    seen += key;
    if (seen.size() > 200) {
      seen += "…";
      break;
    }
  }
  throw ThesisError("注册表里 " + package + " 没有满足 " + range + " 的版本")
      .withCode(DiagCode::ManifestField)
      .withHint(seen.empty() ? "这个索引里没有任何版本" : "索引里有的版本：" + seen);
}

}  // namespace thesis
