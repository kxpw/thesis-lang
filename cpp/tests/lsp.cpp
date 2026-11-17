// 3.3 语言服务器的验收测试。
//
// 验收句：「诊断、悬停显示 `intent` 和 example、跳转、格式化；接进现有的
// VS Code 扩展」。前四项在这里逐条断言；最后一项需要人在装好的 VS Code 里
// 点一遍，见 specs/lsp-design.md §7。
//
// **为什么在进程内驱动 `Server` 而不是起 `thesis-lsp` 进程**：这样不用写
// 帧解析的客户端，测试失败时也能直接看到中间值。stdio 那层（Content-Length
// 帧）是薄薄的一层管道，出错会立刻表现为「编辑器没反应」，比断言更难写、
// 信息量更少。所以测试只钉语义，帧格式由 main.cpp 的代码形状保证。
#include <cstdio>
#include <string>
#include <vector>

#include "lsp/bigstack.h"
#include "lsp/json.h"
#include "lsp/server.h"

using thesis::lsp::Diagnostic;
using thesis::lsp::Json;
using thesis::lsp::Server;

namespace {

int failures = 0;

void check(bool ok, const char *what, const std::string &detail = {}) {
  if (ok) return;
  ++failures;
  std::printf("FAIL %s\n", what);
  if (!detail.empty()) std::printf("     %s\n", detail.c_str());
}

/// 造一条 JSON 消息。`method` 是方法名，`params` 原样塞进去。
Json msg(const char *method, Json params, int id = 0) {
  Json m = thesis::lsp::jobj();
  thesis::lsp::set(m, "jsonrpc", thesis::lsp::jstr("2.0"));
  thesis::lsp::set(m, "method", thesis::lsp::jstr(method));
  if (id > 0) thesis::lsp::set(m, "id", thesis::lsp::jnum(id));
  if (!params.isNull()) thesis::lsp::set(m, "params", std::move(params));
  return m;
}

Json textDocument(const std::string &uri, const std::string &text, int version = 1) {
  Json doc = thesis::lsp::jobj();
  thesis::lsp::set(doc, "uri", thesis::lsp::jstr(uri));
  thesis::lsp::set(doc, "text", thesis::lsp::jstr(text));
  thesis::lsp::set(doc, "version", thesis::lsp::jnum(version));
  Json p = thesis::lsp::jobj();
  thesis::lsp::set(p, "textDocument", std::move(doc));
  return p;
}

Json atPosition(const std::string &uri, long line, long character) {
  Json doc = thesis::lsp::jobj();
  thesis::lsp::set(doc, "uri", thesis::lsp::jstr(uri));
  Json pos = thesis::lsp::jobj();
  thesis::lsp::set(pos, "line", thesis::lsp::jnum(static_cast<double>(line)));
  thesis::lsp::set(pos, "character", thesis::lsp::jnum(static_cast<double>(character)));
  Json p = thesis::lsp::jobj();
  thesis::lsp::set(p, "textDocument", std::move(doc));
  thesis::lsp::set(p, "position", std::move(pos));
  return p;
}

/// 打开一个文档，返回它的诊断。`Server` 是全量同步，所以「打开」就是全文。
std::vector<Diagnostic> openWith(Server &server, const std::string &uri,
                                 const std::string &text) {
  server.handle(msg("textDocument/didOpen", textDocument(uri, text)));
  return server.diagnostics(uri);
}

/// 从 `Server::handle` 的回应里取 `result`。
Json resultOf(Server &server, const Json &request) {
  const auto reply = server.handle(request);
  if (!reply) return thesis::lsp::jnull();
  try {
    return thesis::lsp::parseJson(*reply)["result"];
  } catch (const thesis::lsp::JsonError &) {
    return thesis::lsp::jnull();
  }
}

}  // namespace

int main() {
  // 前端是递归的，主线程 1 MB 栈不够（见 src/lsp/bigstack.h）。
  return thesis::lsp::runWithBigStack([] {
  const std::string uri = "file:///probe.ths";

  // ---- ① JSON 往返：自写的读写必须互相对得上 ----
  //
  // 这是最先要钉的一条。读方向写错时的症状不是「报错」而是
  // 「诊断从不出现」——错误被噎在一层 try/catch 里，表现成
  // 编辑器里永远没有下划线。
  {
    const char *samples[] = {
        "{\"a\":1}",
        "{\"a\":-32601}",
        "{\"a\":{\"b\":-1}}",
        "[1,2.5,-3]",
        "{\"s\":\"\\u4e2d\\u6587 \\n\\t \\\"\"}",
        "{\"t\":true,\"f\":false,\"n\":null}",
        "[]",
        "{}",
        "\"\"",
    };
    for (const char *src : samples) {
      try {
        const Json parsed = thesis::lsp::parseJson(src);
        const std::string again = thesis::lsp::writeJson(parsed);
        // 再解一次，确认写出去的也是合法 JSON。
        const Json twice = thesis::lsp::parseJson(again);
        check(thesis::lsp::writeJson(twice) == again,
              "JSON 写出去要能再读回来", std::string(src) + " -> " + again);
      } catch (const thesis::lsp::JsonError &e) {
        check(false, "JSON 应该能解析", std::string(src) + ": " + e.message);
      }
    }
  }

  // ---- ② 诊断：有错的文件要报错，位置要对 ----
  {
    Server s;
    s.handle(msg("initialize", thesis::lsp::jobj(), 1));
    // 第 3 行少写 otherwise，规则层会拒。
    const std::string src =
        "fn broken(x: Int) -> Int\n"
        "  intent \"missing otherwise\"\n"
        "  when x > 0 → x\n";
    const auto diags = openWith(s, uri, src);
    check(diags.size() == 1, "诊断应该恰好一条",
          diags.empty() ? "一条都没有" : "有 " + std::to_string(diags.size()) + " 条");
    if (!diags.empty()) {
      check(diags[0].severity == "error", "语法/规则错应该是 error", diags[0].severity);
      check(diags[0].message.find("otherwise") != std::string::npos,
            "报错要提到 otherwise", diags[0].message);
      check(diags[0].code != 0, "诊断要带错误码", std::to_string(diags[0].code));
    }
  }

  // ---- ①b 诊断：合法文件不能有错，警告要是 warning ----
  {
    Server s;
    s.handle(msg("initialize", thesis::lsp::jobj(), 1));
    const std::string src =
        "fn half(x: Int) -> Int\n"
        "  intent \"halve\"\n"
        "  example half(4) => 2\n"
        "  otherwise → x / 2\n";
    const auto diags = openWith(s, uri, src);
    check(diags.empty(), "合法文件不应该有诊断",
          diags.empty() ? "" : diags[0].message);
  }

  // ---- ② 悬停：要显示 intent 原文和 example ----
  {
    Server s;
    s.handle(msg("initialize", thesis::lsp::jobj(), 1));
    const std::string src =
        "fn half(x: Int) -> Int\n"
        "  intent \"把 x 减半\"\n"
        "  example half(4) => 2\n"
        "  otherwise → x / 2\n"
        "\n"
        "fn main(out: Console) -> Unit\n"
        "  intent \"probe\"\n"
        "  otherwise → println(out, half(10))\n";
    openWith(s, uri, src);
    // 光标落在 `half(10)` 的 `half` 上：第 8 行（0 起 7），第 23 列附近。
    const long line = 7;
    const std::string &callLine = "  otherwise → println(out, half(10))";
    const long col = static_cast<long>(callLine.find("half"));
    const Json r = resultOf(s, msg("textDocument/hover", atPosition(uri, line, col), 2));
    const std::string value = r["contents"]["value"].asString();
    check(!value.empty(), "悬停要有内容", thesis::lsp::writeJson(r));
    check(value.find("把 x 减半") != std::string::npos,
          "悬停要显示 intent 原文", value);
    check(value.find("example") != std::string::npos,
          "悬停要显示 example", value);
    check(value.find("half(4) => 2") != std::string::npos,
          "悬停的 example 要用源码写法", value);
    check(value.find("fn half(x: Int) -> Int") != std::string::npos,
          "悬停要显示签名", value);
  }

  // ---- ③ 跳转：从调用处指到声明 ----
  {
    Server s;
    s.handle(msg("initialize", thesis::lsp::jobj(), 1));
    const std::string src =
        "fn half(x: Int) -> Int\n"
        "  intent \"halve\"\n"
        "  example half(4) => 2\n"
        "  otherwise → x / 2\n"
        "\n"
        "fn main(out: Console) -> Unit\n"
        "  intent \"probe\"\n"
        "  otherwise → println(out, half(10))\n";
    openWith(s, uri, src);
    const long line = 7;
    const std::string &callLine = "  otherwise → println(out, half(10))";
    const long col = static_cast<long>(callLine.find("half"));
    const Json r = resultOf(s, msg("textDocument/definition", atPosition(uri, line, col), 3));
    check(r.isArray() && !r.items.empty(), "跳转要返回一个位置",
          thesis::lsp::writeJson(r));
    if (r.isArray() && !r.items.empty()) {
      const Json &loc = r.items[0];
      check(loc["uri"].asString() == uri, "跳转要指回同一个文件", loc["uri"].asString());
      // 声明在第 1 行（0 起 0）。
      check(loc["range"]["start"]["line"].asInt() == 0,
            "跳转要指到声明的行",
            std::to_string(loc["range"]["start"]["line"].asInt()));
      check(loc["range"]["start"]["character"].asInt() == 3,
            "跳转要指到名字的列",
            std::to_string(loc["range"]["start"]["character"].asInt()));
    }
  }

  // ---- ④ 格式化：`->` 要规范成 `→` ----
  {
    Server s;
    s.handle(msg("initialize", thesis::lsp::jobj(), 1));
    // 分支位置写成 `->`，formatter 应该改成 `→`。
    const std::string src =
        "fn half(x: Int) -> Int\n"
        "  intent \"halve\"\n"
        "  example half(4) => 2\n"
        "  otherwise -> x / 2\n";
    openWith(s, uri, src);
    Json p = thesis::lsp::jobj();
    thesis::lsp::set(p, "textDocument", thesis::lsp::jobj());
    thesis::lsp::set(p.members["textDocument"], "uri", thesis::lsp::jstr(uri));
    const Json r = resultOf(s, msg("textDocument/formatting", p, 4));
    check(r.isArray() && !r.items.empty(), "格式化要返回一个 edit",
          thesis::lsp::writeJson(r));
    if (r.isArray() && !r.items.empty()) {
      const std::string newText = r.items[0]["newText"].asString();
      check(newText.find("otherwise → x / 2") != std::string::npos,
            "格式化要把 -> 改成 →", newText);
      check(newText.find("otherwise -> ") == std::string::npos,
            "格式化后不应该还有 -> 分支", newText);
    }
  }

  // ---- ④b 已经格式化好的文件不返回编辑 ----
  {
    Server s;
    s.handle(msg("initialize", thesis::lsp::jobj(), 1));
    const std::string src =
        "fn half(x: Int) -> Int\n"
        "  intent \"halve\"\n"
        "  example half(4) => 2\n"
        "  otherwise → x / 2\n";
    openWith(s, uri, src);
    Json p = thesis::lsp::jobj();
    thesis::lsp::set(p, "textDocument", thesis::lsp::jobj());
    thesis::lsp::set(p.members["textDocument"], "uri", thesis::lsp::jstr(uri));
    const Json r = resultOf(s, msg("textDocument/formatting", p, 5));
    check(r.isArray() && r.items.empty(), "已格式化的文件不该有 edit",
          thesis::lsp::writeJson(r));
  }

  // ---- ⑤ 悬停/跳转在空白处不能崩 ----
  {
    Server s;
    s.handle(msg("initialize", thesis::lsp::jobj(), 1));
    openWith(s, uri, "fn f() -> Int\n  intent \"x\"\n  otherwise → 1\n");
    const Json h = resultOf(s, msg("textDocument/hover", atPosition(uri, 0, 0), 6));
    check(h.isNull(), "空白处悬停应该返回 null", thesis::lsp::writeJson(h));
    const Json d = resultOf(s, msg("textDocument/definition", atPosition(uri, 99, 0), 7));
    check(d.isNull(), "越界位置跳转应该返回 null", thesis::lsp::writeJson(d));
  }

  // ---- ⑥ 未知方法要有回应（否则编辑器会一直等）----
  {
    Server s;
    const auto reply = s.handle(msg("textDocument/completion", thesis::lsp::jobj(), 8));
    check(reply.has_value(), "未知请求必须回应");
    if (reply) {
      const Json r = thesis::lsp::parseJson(*reply);
      check(!r["error"].isNull(), "未知方法要返回 error", *reply);
    }
    // 未知**通知**不该回应。
    const auto noReply = s.handle(msg("textDocument/willSave", thesis::lsp::jobj()));
    check(!noReply.has_value(), "未知通知不该回应");
  }

  if (failures == 0) std::printf("ok  语言服务器（诊断 / 悬停 / 跳转 / 格式化）\n");
  return failures == 0 ? 0 : 1;
  });
}
