// LSP 的 stdio 传输层：Content-Length 帧 + 一行一条消息。
//
// LSP 的帧格式（和 HTTP 很像，但没有状态）：
//
//   Content-Length: 123\r\n
//   \r\n
//   {"jsonrpc":"2.0",...}
//
// 读的时候必须**按字节**读，不能按行读再拼——`Content-Length` 数的是
// 报文体字节数，报文体里可能有换行（JSON 字符串里的 `\n` 是转义过的，
// 但错误信息里可能带真的换行）。
//
// 写的时候一定要 flush：编辑器在等回应，缓冲住就是死锁。
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "lsp/bigstack.h"
#include "lsp/json.h"
#include "lsp/server.h"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

/// 把 stdin/stdout 切到二进制模式。
///
/// **不切就完蛋**：Windows 的文本模式会把每个 `\n` 写成 `\r\n`，
/// 于是我们的帧头变成 `\r\r\n\r\r\n`（多了两个 `\r`）——按规范解析
/// `Content-Length` 的客户端会在这种帧上直接失败。更阴的是写入方向：
/// `Content-Length` 数的是**字节数**，而文本模式会往报文体里偷偷塞 `\r`，
/// 于是声明长度和实际长度对不上。
/// 读方向同样要切：文本模式会把 `\r\n` 融合成 `\n`，`fread` 拿到的字节
/// 就比 `Content-Length` 声明的少，读帧会永久卡住。
void setBinaryStdio() {
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#endif
}

/// 从 stdin 读一帧。EOF 时返回 false。
bool readFrame(std::string &body) {
  size_t length = 0;
  bool sawLength = false;
  std::string line;
  // 读头部，直到空行。
  for (;;) {
    line.clear();
    int c;
    bool any = false;
    while ((c = std::fgetc(stdin)) != EOF) {
      any = true;
      if (c == '\n') break;
      if (c != '\r') line += static_cast<char>(c);
    }
    if (!any && line.empty()) return false;  // 真 EOF
    if (line.empty()) break;                 // 头部结束
    if (line.compare(0, 15, "Content-Length:") == 0) {
      length = static_cast<size_t>(std::strtoul(line.c_str() + 15, nullptr, 10));
      sawLength = true;
    }
    // 其余头部（Content-Type 等）忽略——LSP 只用 Content-Length。
  }
  if (!sawLength) return false;

  body.assign(length, '\0');
  size_t got = 0;
  while (got < length) {
    const size_t n = std::fread(&body[got], 1, length - got, stdin);
    if (n == 0) return false;
    got += n;
  }
  return true;
}

/// 写一帧并立刻 flush。
void writeFrame(const std::string &body) {
  std::fprintf(stdout, "Content-Length: %zu\r\n\r\n", body.size());
  std::fwrite(body.data(), 1, body.size(), stdout);
  std::fflush(stdout);
}

/// 把诊断推给客户端。`publishDiagnostics` 是通知，不需要回应。
void publish(thesis::lsp::Server &server, const std::string &uri) {
  using namespace thesis::lsp;
  Json params = jobj();
  set(params, "uri", jstr(uri));

  Json items = jarr();
  for (const Diagnostic &d : server.diagnostics(uri)) {
    Json item = jobj();
    Json rng = jobj();
    set(rng, "start", jobj());
    set(rng.members["start"], "line", jnum(d.range.start.line));
    set(rng.members["start"], "character", jnum(d.range.start.character));
    set(rng, "end", jobj());
    set(rng.members["end"], "line", jnum(d.range.end.line));
    set(rng.members["end"], "character", jnum(d.range.end.character));
    set(item, "range", std::move(rng));
    // LSP 的 severity 是数字：1=Error, 2=Warning, 3=Information, 4=Hint。
    set(item, "severity", jnum(d.severity == "warning" ? 2 : 1));
    set(item, "source", jstr("thesis"));
    set(item, "message", jstr(d.message));
    if (d.code != 0) set(item, "code", jnum(static_cast<double>(d.code)));
    push(items, std::move(item));
  }
  set(params, "diagnostics", std::move(items));

  Json msg = jobj();
  set(msg, "jsonrpc", jstr("2.0"));
  set(msg, "method", jstr("textDocument/publishDiagnostics"));
  set(msg, "params", std::move(params));
  writeFrame(writeJson(msg));
}

}  // namespace

int main() {
  // 前端是递归的，Windows 主线程 1 MB 栈会直接爆掉（退出码 0xC00000FD）。
  // 详见 src/lsp/bigstack.h。
  return thesis::lsp::runWithBigStack([] {
  setBinaryStdio();
  thesis::lsp::Server server;
  std::string body;
  while (readFrame(body)) {
    thesis::lsp::Json msg;
    try {
      msg = thesis::lsp::parseJson(body);
    } catch (const thesis::lsp::JsonError &e) {
      // 报文体解析不了：LSP 没有「回应一条坏消息」的办法（连 id 都拿不到）。
      // 记到 stderr 就好，编辑器会把它显示在输出面板里。
      std::fprintf(stderr, "thesis-lsp: JSON 解析失败: %s\n", e.message.c_str());
      continue;
    }

    const std::string method = msg["method"].asString();
    const bool isExit = method == "exit";

    const std::optional<std::string> reply = server.handle(msg);
    if (reply) writeFrame(*reply);

    // didOpen/didChange 之后推诊断。放在这里而不是 Server 里，是因为
    // 「什么时候推送」是传输层的事，Server 只负责算。
    if (method == "textDocument/didOpen" || method == "textDocument/didChange") {
      publish(server, msg["params"]["textDocument"]["uri"].asString());
    }
    if (isExit) break;
  }
  return 0;
  });
}
