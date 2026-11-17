// LSP 服务器：把编译器当作库来用，而不是起子进程。
//
// 为什么在进程内（见 specs/lsp-design.md §1）：编辑时要按**每次按键**的速度
// 重算，起子进程的代价比计算本身还大；而且编译器已经编译成库了，
// 复用它不需要重复一套词法和语法分析。
//
// 这个类只做「收到一条消息 → 产出一条/零条回应」，**不碰 stdin/stdout**。
// 传输层在 lsp_stdio.cpp —— 分得这么开是为了让测试能直接喂消息，
// 不必真的开一个进程。
#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "lsp/json.h"

namespace thesis {
namespace lsp {

/// LSP 里的位置。0 起，按 UTF-16 码元计（这是编辑器的约定，和编译器的
/// 「1 起、按码点计」**不一致**，转换只在 server.cpp 里做）。
struct Position {
  long line = 0;
  long character = 0;
};

struct Range {
  Position start;
  Position end;
};

struct Diagnostic {
  Range range;
  std::string severity;  // "error" | "warning"
  std::string message;
  /// `ThesisError::code` 的十进制写法。编辑器显示成徽标，人读还是 message。
  long code = 0;
  /// 编译器给出的结构化修复（`Warning` 才有）。空表示「没修」。
  /// 3.3 的验收不含 code action，留在这里是为了不丢数据。
  std::string code_action_text;
};

/// 一个打开了的文档。
struct Document {
  std::string uri;
  std::string text;
  /// 编辑次数。didChange 递增，但不参与任何语义（v0 是全量重算）。
  int version = 0;
};

class Server {
public:
  /// 处理一条消息。请求返回回应（JSON 字符串）；通知返回空 optional。
  std::optional<std::string> handle(const Json &msg);

  /// 当前已发布到某个文档的诊断。测试用；stdio 层推送时读它。
  std::vector<Diagnostic> diagnostics(const std::string &uri) const;

private:
  Json onInitialize(const Json &params);
  void onDidOpen(const Json &params);
  void onDidChange(const Json &params);
  void onDidClose(const Json &params);
  Json onHover(const Json &params);
  Json onDefinition(const Json &params);
  Json onFormatting(const Json &params);

  /// 重算一个文档的诊断并记下来。
  void refresh(const Document &doc);
  std::vector<Diagnostic> analyze(const Document &doc) const;

  std::map<std::string, Document> docs_;
  std::map<std::string, std::vector<Diagnostic>> published_;
  bool initialized_ = false;
};

Json makeResult(int64_t id, Json result);
Json makeError(int64_t id, int code, const std::string &message);

}  // namespace lsp
}  // namespace thesis
