// `isIoBuiltinName` 认领的那一大片（fs / net / http / process / clock / env / println …）。
//
// 从 `types_call.cpp` 搬出来的：那个文件已经顶到行数上限，而这一片是**唯一**
// 按「碰外部世界」聚在一起的分组。签名规则全在这里；调用解析留在原处。
//
// 返回 true 表示「这个名字归这里的规则管」，`result` 已经写好。
#include <string>

#include "thesis/emit_internal.h"
#include "thesis/types_internal.h"

namespace thesis::types_detail {

bool inferIoBuiltin(Impl &impl, Expr &e, const Scope &scope, const std::string &name,
                    size_t argc, Ty &result) {
  if (!isIoBuiltinName(name)) return false;
    // 能力规则：I/O 内建只能在带了对应能力形参的函数里调 —— 没有能力形参的
    // 函数是纯的，这不是约定而是编译器保证（ROADMAP 2.1）。
    // 能力的**值**从形参来，所以这里查的是当前函数的形参表。
    const std::string capability = capabilityOfIoBuiltin(name);
    if (impl.currentFn != nullptr && !fnHasCapability(*impl.currentFn, capability)) {
      // 提示里的形参名按能力取：写 `fs: Env` 会让人以为环境变量存在文件系统里。
      const std::string paramName = capability == "Console" ? "out" :
                                     capability == "Env" ? "env" :
                                     capability == "Process" ? "proc" :
                                     capability == "Clock" ? "clock" :
                                     capability == "Net" ? "net" : "fs";
      throw impl.err(DiagCode::ImpureCall,
                     "纯函数 " + impl.currentFn->name + " 不能调用 " + name + "：它要 " + capability, e.line)
          .withHint("给 " + impl.currentFn->name + " 加一个 " + capability +
                    " 形参（写 `" + impl.currentFn->name + "(…, " +
                    paramName + ": " + capability +
                    ")`），再把它传进来；没有能力形参的函数保持纯");
    }
    if (name == "replay_fs" || name == "replay_console") {
      // `replay_fs(磁带路径) -> Fs` / `replay_console(磁带路径) -> Console`。
      // 它们返回能力值，所以只能出现在能拿到对应能力的地方；example 的调用
      // 表达式按所属函数的形参表检查（checkExample 把 currentFn 设成 owner）。
      if (argc != 1)
        throw impl.err(DiagCode::WrongArgCount, name + " 需要 1 个参数", e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(0), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的磁带路径需要 Text", e.line);
      result = Ty::capability(name == "replay_fs" ? "Fs" : "Console");
      return true;
    }
    if (name == "http_serve" || name == "http_serve_with_fs" || name == "http_serve_tls" || name == "http_serve_tls_with_fs") {
      const bool withFs = name == "http_serve_with_fs" || name == "http_serve_tls_with_fs";
      const bool tls = name == "http_serve_tls" || name == "http_serve_tls_with_fs";
      const size_t offset = (withFs ? 1 : 0) + (tls ? 2 : 0);
      if (argc != 5 + offset) throw impl.err(DiagCode::WrongArgCount, name + " 的参数个数不正确", e.line);
      const Ty netType = implInfer(impl, e.argAt(0), scope);
      if (!capabilityIs(netType, "Net"))
        throw impl.err(DiagCode::ArgTypeMismatch, "http_serve 的第一个参数需要 Net", e.line);
      const Ty textType(Ty::Text), intType(Ty::Int);
      if (withFs && !capabilityIs(implInfer(impl, e.argAt(1), scope), "Fs"))
        throw impl.err(DiagCode::ArgTypeMismatch, "http_serve_with_fs 的第二个参数需要 Fs", e.line);
      if (withFs) requireCallerCapabilities(impl, {Ty::capability("Fs")}, name, e.line);
      if (tls) {
        const Ty bytes(Ty::Bytes);
        for (size_t i : {size_t{1} + (withFs ? 1 : 0), size_t{2} + (withFs ? 1 : 0)})
          if (implInfer(impl, e.argAt(i), scope, &bytes).kind != Ty::Bytes)
            throw impl.err(DiagCode::ArgTypeMismatch, name + " 的证书和密钥需要 Bytes", e.line);
      }
      if (implInfer(impl, e.argAt(1 + offset), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "http_serve 的 host 需要 Text", e.line);
      for (size_t i : {size_t{2} + offset, size_t{3} + offset})
        if (implInfer(impl, e.argAt(i), scope, &intType).kind != Ty::Int)
          throw impl.err(DiagCode::ArgTypeMismatch, "http_serve 的 port 和 max_requests 需要 Int", e.line);
      const Ty actual = implInfer(impl, e.argAt(4 + offset), scope);
      if (actual.kind != Ty::Closure || actual.params.size() != 1 + (withFs ? 1 : 0) || !actual.ret ||
          (withFs && !capabilityIs(actual.params.front(), "Fs")))
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的 handler 签名不正确", e.line);
      const Ty &request = actual.params.back();
      const Ty &reply = *actual.ret;
      auto requireRecord = [&](const Ty &type, const char *variant, const std::vector<Ty> &fields,
                               const std::vector<std::string> &names) {
        const auto declaration = impl.enumNames.find(type.enumName);
        if ((type.kind != Ty::Variant && type.kind != Ty::Payload) || declaration == impl.enumNames.end() ||
            !impl.program.decls[declaration->second].en.typeParams.empty() ||
            !impl.program.decls[declaration->second].en.genericOrigin.empty())
          throw impl.err(DiagCode::ArgTypeMismatch, std::string("http_serve 的 ") + variant + " 必须是具体记录", e.line);
        const auto found = impl.variantInfo.find({type.enumName, variant});
        if (impl.enumVariants(type.enumName).size() != 1 || found == impl.variantInfo.end() ||
            found->second.fields.size() != fields.size() || found->second.fieldNames != names)
          throw impl.err(DiagCode::ArgTypeMismatch, std::string("http_serve 的 ") + variant + " 声明形状不正确", e.line);
        for (size_t i = 0; i < fields.size(); ++i)
          if (!resultCompatible(found->second.fields[i], fields[i]))
            throw impl.err(DiagCode::ArgTypeMismatch, std::string("http_serve 的 ") + variant + " 字段类型不正确", e.line);
      };
      requireRecord(request, "HttpRequest", {textType, textType, Ty::list(textType), Ty(Ty::Bytes)},
                    {"method", "target", "headers", "body"});
      requireRecord(reply, "HttpReply", {intType, Ty::list(textType), Ty(Ty::Bytes)},
                    {"status", "headers", "body"});
      const std::string errorName = builtinEnumName(impl, tls ? "TlsServeError" : "NetError");
      const std::vector<std::string> errorVariants = tls ? std::vector<std::string>{"ListenFailed", "Configuration", "AcceptFailed", "Cancelled"}
          : std::vector<std::string>{"BindFailed", "ConnectFailed", "ResolveFailed", "AcceptFailed",
                                    "SendFailed", "RecvFailed", "Closed", "InvalidHandle",
                                    "PermissionDenied", "Cancelled"};
      if (impl.enumVariants(errorName).size() != errorVariants.size())
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的 NetError 声明形状不正确", e.line);
      for (const auto &variant : errorVariants) {
        const auto found = impl.variantInfo.find({errorName, variant});
        if (found == impl.variantInfo.end() || !found->second.fields.empty())
          throw impl.err(DiagCode::ArgTypeMismatch, name + " 的 NetError 变体不正确", e.line);
      }
      // The bridge emits the actual module's layouts after schema validation;
      // protocol DTOs need not share a caller-local nominal enum identity.
      result = Ty::result(intType, Ty::variant(errorName, ""));
      return true;
    }
    if (isHttpBuiltinName(name)) {
      // 6.2 的 HTTP 客户端（specs/stdlib2-design.md §4 定下的接口形状）：
      //   http_get(net, url)                      -> Result<HttpResponse, HttpError>
      //   http_post(net, url, body, content_type) -> Result<HttpResponse, HttpError>
      //   fake_net_response(net, url, response)   -> Net
      // 两个枚举由 `parser.cpp` 按需注入（见到这三个名字或两个类型名）。
      const size_t want = name == "fake_net_response" ? 3 : (name == "http_post" ? 4 : 2);
      if (argc != want)
        throw impl.err(DiagCode::WrongArgCount,
                       name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                           std::to_string(argc) + " 个",
                       e.line);
      const Ty netType = implInfer(impl, e.argAt(0), scope);
      if (!capabilityIs(netType, "Net"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Net 能力，给的是 " + netType.displayName(),
                       e.line)
            .withHint("Net 从函数的形参表里来：`fn fetch(net: Net, url: Text)`，"
                      "由 main 往下传");
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的 URL 需要 Text", e.line);
      const std::string okName = builtinEnumName(impl, "HttpResponse");
      const std::string errName = builtinEnumName(impl, "HttpError");
      if (name == "fake_net_response") {
        // 第三个参数必须是一个真的 `HttpResponse` 值：预置表的键是「谁回答的」，
        // 值就是这个单变体的三个字段，写错类型到了发射器就没有字段可拆。
        const Ty response = implInfer(impl, e.argAt(2), scope);
        const bool isResponse =
            (response.kind == Ty::Variant || response.kind == Ty::Payload) &&
            response.enumName == okName;
        if (!isResponse)
          throw impl.err(DiagCode::ArgTypeMismatch,
                         "fake_net_response 的第三个参数需要 HttpResponse，给的是 " +
                             response.displayName(),
                         e.line)
              .withHint("造一个：`HttpResponse.HttpResponse(200, [\"Content-Type: text/plain\"], "
                        "\"hi\")`");
        result = Ty::capability("Net");
        return true;
      }
      if (name == "http_post") {
        if (implInfer(impl, e.argAt(2), scope, &textType).kind != Ty::Text)
          throw impl.err(DiagCode::ArgTypeMismatch, "http_post 的正文需要 Text", e.line);
        if (implInfer(impl, e.argAt(3), scope, &textType).kind != Ty::Text)
          throw impl.err(DiagCode::ArgTypeMismatch,
                         "http_post 的 content_type 需要 Text", e.line)
              .withHint("写 `\"text/plain\"` 或 `\"application/json\"`：它进 Content-Type 头");
      }
      result = Ty::result(Ty::variant(okName, ""), Ty::variant(errName, ""));
      return true;
    }
    if (name == "fs_read" || name == "fs_read_bytes") {
      // `fs_read(fs, path) -> Result<Text, IoError>`
      // `fs_read_bytes(fs, path) -> Result<Bytes, IoError>`
      // 两者只差结果的类型：`fs_read` 会拒绝非 UTF-8，`fs_read_bytes` 原样返回。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, name + " 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的路径需要 Text", e.line);
      result = Ty::result(name == "fs_read" ? Ty(Ty::Text) : Ty(Ty::Bytes),
                          Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return true;
    }
    if (name == "fs_write" || name == "fs_append") {
      // `fs_write(fs, path, text) -> Result<Unit, IoError>`
      if (argc != 3)
        throw impl.err(DiagCode::WrongArgCount, name + " 需要 3 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的路径需要 Text", e.line);
      if (implInfer(impl, e.argAt(2), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的内容需要 Text", e.line);
      result = Ty::result(Ty(Ty::Unit), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return true;
    }
    if (name == "fs_list") {
      // `fs_list(fs, dir) -> Result<List<Text>, IoError>`
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "fs_list 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_list 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "fs_list 的目录需要 Text", e.line);
      result = Ty::result(Ty::list(Ty(Ty::Text)), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return true;
    }
    if (name == "fs_exists") {
      // `fs_exists(fs, path) -> Bool`：唯一一个不返回 `Result` 的文件函数
      // （「存在吗」这个问题本身不失败），照 ROADMAP 表格。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "fs_exists 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_exists 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "fs_exists 的路径需要 Text", e.line);
      result = Ty(Ty::Bool);
      return true;
    }
    if (name == "fs_open_read" || name == "fs_open_write" || name == "fs_open_append") {
      // `fs_open_read(fs, path)  -> Result<FileReader, IoError>`
      // `fs_open_write(fs, path) -> Result<FileWriter, IoError>`（覆盖）
      // `fs_open_append(fs, path)-> Result<FileWriter, IoError>`（创建/追加）
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, name + " 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的路径需要 Text", e.line);
      result = Ty::result(Ty::resource(name == "fs_open_read" ? "FileReader" : "FileWriter"),
                          Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return true;
    }
    if (name == "fs_read_chunk") {
      // `fs_read_chunk(fs, reader, max_bytes) -> Result<Bytes, IoError>`
      if (argc != 3)
        throw impl.err(DiagCode::WrongArgCount, "fs_read_chunk 需要 3 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_read_chunk 的第一个参数需要 Fs 能力，给的是 " +
                           fsType.displayName(),
                       e.line);
      const Ty reader = implInfer(impl, e.argAt(1), scope);
      if (!resourceIs(reader, "FileReader"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_read_chunk 的第二个参数需要 FileReader，给的是 " +
                           reader.displayName(),
                       e.line)
            .withHint("读句柄来自 fs_open_read：`let reader = fs_open_read(fs, path)`");
      if (implInfer(impl, e.argAt(2), scope).kind != Ty::Int)
        throw impl.err(DiagCode::ArgTypeMismatch, "fs_read_chunk 的上限需要 Int", e.line);
      result = Ty::result(Ty(Ty::Bytes), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return true;
    }
    if (name == "fs_read_line") {
      // `fs_read_line(fs, reader) -> Result<Option<Text>, IoError>`
      // EOF 是 `Ok(None)`、空行是 `Ok(Some(""))`；两者必须分开。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "fs_read_line 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_read_line 的第一个参数需要 Fs 能力，给的是 " +
                           fsType.displayName(),
                       e.line);
      const Ty reader = implInfer(impl, e.argAt(1), scope);
      if (!resourceIs(reader, "FileReader"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_read_line 的第二个参数需要 FileReader，给的是 " +
                           reader.displayName(),
                       e.line)
            .withHint("读句柄来自 fs_open_read：`let reader = fs_open_read(fs, path)`");
      result = Ty::result(Ty::option(Ty(Ty::Text)), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return true;
    }
    if (name == "fs_write_bytes") {
      // `fs_write_bytes(fs, writer, bytes) -> Result<Unit, IoError>`
      if (argc != 3)
        throw impl.err(DiagCode::WrongArgCount, "fs_write_bytes 需要 3 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_write_bytes 的第一个参数需要 Fs 能力，给的是 " +
                           fsType.displayName(),
                       e.line);
      const Ty writer = implInfer(impl, e.argAt(1), scope);
      if (!resourceIs(writer, "FileWriter"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_write_bytes 的第二个参数需要 FileWriter，给的是 " +
                           writer.displayName(),
                       e.line)
            .withHint("写句柄来自 fs_open_write / fs_open_append："
                      "`let writer = fs_open_write(fs, path)`");
      const Ty bytesType = implInfer(impl, e.argAt(2), scope);
      if (bytesType.kind != Ty::Bytes)
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_write_bytes 的负载需要 Bytes，给的是 " + bytesType.displayName(),
                       e.line)
            .withHint("文本先过 text_bytes：`fs_write_bytes(fs, writer, text_bytes(s))`");
      result = Ty::result(Ty(Ty::Unit), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return true;
    }
    if (name == "fs_close") {
      // `fs_close(fs, handle) -> Unit`：Reader 或 Writer 都接受；幂等，
      // 所以和 `net_close` 一样不为「关不上」开错误支。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "fs_close 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_close 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty handle = implInfer(impl, e.argAt(1), scope);
      if (!resourceIs(handle, "FileReader") && !resourceIs(handle, "FileWriter"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_close 的第二个参数需要 FileReader 或 FileWriter，给的是 " +
                           handle.displayName(),
                       e.line)
            .withHint("fs_close 只关文件句柄：`fs_close(fs, reader)` / "
                      "`fs_close(fs, writer)`；网络句柄用 net_close");
      result = Ty(Ty::Unit);
      return true;
    }
    if (name == "fs_remove" || name == "fs_mkdir" || name == "fs_stat") {
      // `fs_remove(fs, path) -> Result<Unit, IoError>`
      // `fs_mkdir(fs, path)  -> Result<Unit, IoError>`
      // `fs_stat(fs, path)   -> Result<FileStat, IoError>`
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount,
                       name + " 需要 2 个参数，给了 " + std::to_string(argc) + " 个",
                       e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的路径需要 Text", e.line);
      result = Ty::result(name == "fs_stat" ? Ty::variant(builtinEnumName(impl, "FileStat"), "") : Ty(Ty::Unit),
                          Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return true;
    }
    if (name == "fs_rename") {
      // `fs_rename(fs, from, to) -> Result<Unit, IoError>`
      if (argc != 3)
        throw impl.err(DiagCode::WrongArgCount, "fs_rename 需要 3 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_rename 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      for (size_t i = 1; i < argc; ++i)
        if (implInfer(impl, e.argAt(i), scope, &textType).kind != Ty::Text)
          throw impl.err(DiagCode::ArgTypeMismatch, "fs_rename 的路径需要 Text", e.line);
      result = Ty::result(Ty(Ty::Unit), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return true;
    }
    if (isNetBuiltinName(name)) {
      // ROADMAP 6.2 的七个网络内建。签名照 specs/net-design.md §2：
      //   net_listen(net, host, port)        -> Result<Listener, NetError>
      //   net_local_port(net, listener)      -> Result<Int, NetError>
      //   net_accept(net, listener)          -> Result<Connection, NetError>
      //   net_connect(net, host, port)       -> Result<Connection, NetError>
      //   net_send(net, conn, bytes)         -> Result<Int, NetError>
      //   net_recv(net, conn, max_bytes)     -> Result<Bytes, NetError>
      //   net_close(net, listener|conn)      -> Unit（幂等，不为不会改变决策的失败开错误支）
      const size_t want = name == "net_listen" || name == "net_connect" ? 3
                          : name == "net_local_port" || name == "net_accept" ||
                                  name == "net_close" ? 2
                                                            : 3;
      if (argc != want)
        throw impl.err(DiagCode::WrongArgCount,
                       name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                           std::to_string(argc) + " 个",
                       e.line);
      const Ty netType = implInfer(impl, e.argAt(0), scope);
      if (!capabilityIs(netType, "Net"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Net 能力，给的是 " + netType.displayName(),
                       e.line)
            .withHint("Net 从函数的形参表里来：`fn serve(net: Net)`，由 main 往下传");
      const Ty textType(Ty::Text);
      const Ty errorType = Ty::variant(builtinEnumName(impl, "NetError"), "");
      if (name == "net_listen" || name == "net_connect") {
        if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
          throw impl.err(DiagCode::ArgTypeMismatch, name + " 的主机需要 Text", e.line);
        if (implInfer(impl, e.argAt(2), scope).kind != Ty::Int)
          throw impl.err(DiagCode::ArgTypeMismatch, name + " 的端口需要 Int", e.line);
        result = Ty::result(Ty::resource(name == "net_listen" ? "Listener" : "Connection"),
                            errorType);
        return true;
      }
      if (name == "net_local_port" || name == "net_accept") {
        const Ty handle = implInfer(impl, e.argAt(1), scope);
        if (!resourceIs(handle, "Listener"))
          throw impl.err(DiagCode::ArgTypeMismatch,
                         name + " 的第二个参数需要 Listener，给的是 " + handle.displayName(),
                         e.line)
              .withHint("监听句柄来自 net_listen：`let listener = net_listen(net, host, port)`");
        result = name == "net_local_port" ? Ty::result(Ty(Ty::Int), errorType)
                                          : Ty::result(Ty::resource("Connection"), errorType);
        return true;
      }
      if (name == "net_close") {
        // 两个内建资源类型共用同一个关闭原语；别的类型报 T0414（设计稿 §2）。
        const Ty handle = implInfer(impl, e.argAt(1), scope);
        if (!handle.isResource())
          throw impl.err(DiagCode::ArgTypeMismatch,
                         "net_close 的第二个参数需要 Listener 或 Connection，给的是 " +
                             handle.displayName(),
                         e.line)
              .withHint("net_close 只关网络句柄：`net_close(net, listener)` / "
                        "`net_close(net, conn)`");
        result = Ty(Ty::Unit);
        return true;
      }
      const Ty conn = implInfer(impl, e.argAt(1), scope);
      if (!resourceIs(conn, "Connection"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第二个参数需要 Connection，给的是 " + conn.displayName(),
                       e.line)
            .withHint("连接句柄来自 net_accept / net_connect");
      if (name == "net_send") {
        const Ty bytesType = implInfer(impl, e.argAt(2), scope);
        if (bytesType.kind != Ty::Bytes)
          throw impl.err(DiagCode::ArgTypeMismatch,
                         "net_send 的负载需要 Bytes，给的是 " + bytesType.displayName(),
                         e.line)
              .withHint("文本先过 text_bytes：`net_send(net, conn, text_bytes(response))`");
        result = Ty::result(Ty(Ty::Int), errorType);
        return true;
      }
      if (implInfer(impl, e.argAt(2), scope).kind != Ty::Int)
        throw impl.err(DiagCode::ArgTypeMismatch, "net_recv 的上限需要 Int", e.line);
      result = Ty::result(Ty(Ty::Bytes), errorType);
      return true;
    }
    if (name == "env_get") {
      // `env_get(env, name) -> Option<Text>`（ROADMAP 7.6）。
      //
      // 1.9 起 `env_get` 返回 `Option<Text>`，7.6 只改**第一个参数**：`Env` 从
      // 占位名变成真能力。旧的一参数写法要报 T0413 并写明新写法 ——
      // 和 1.9 处理 `list_get` / `text_to_int` 那批「旧参数个数」是同一套流程。
      if (argc == 1)
        throw impl.err(DiagCode::WrongArgCount, "env_get 参数数量错误", e.line)
            .withHint("新写法：env_get(env, name) 返回 Option<Text>；`Env` 现在是能力形参"
                      "（specs/automation-design.md §3）");
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "env_get 参数数量错误", e.line);
      const Ty envType = implInfer(impl, e.argAt(0), scope);
      if (!envType.isCapability() || envType.displayName() != "Env")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "env_get 的第一个参数需要 Env 能力，给的是 " + envType.displayName(),
                       e.line)
            .withHint("env_get(env, name)：`Env` 从 7.6 起是能力形参，从函数的形参表里来");
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "env_get 的名字需要 Text", e.line);
      result = Ty::option(Ty(Ty::Text));
      return true;
    }
    if (name == "run_process") {
      // `run_process(proc, command) -> Result<ProcessOutput, ProcessError>`
      // （ROADMAP 4.5）。退出码在 `ProcessOutput.code` 里、**不是** `Err`
      // ——非零退出码是被调用程序的正常回答，见 specs/stdlib2-design.md §2.2。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "run_process 需要 2 个参数", e.line);
      const Ty procType = implInfer(impl, e.argAt(0), scope);
      if (!procType.isCapability() || procType.displayName() != "Process")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "run_process 的第一个参数需要 Process 能力，给的是 " +
                           procType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "run_process 的命令需要 Text", e.line);
      result = Ty::result(Ty::variant(builtinEnumName(impl, "ProcessOutput"), ""),
                          Ty::variant(builtinEnumName(impl, "ProcessError"), ""));
      return true;
    }
    if (name == "now_seconds" || name == "now_millis" || name == "sleep_seconds" ||
        name == "format_time") {
      // ROADMAP 4.5 的时钟：第一个形参一律是 `Clock` 能力（specs/stdlib2-design.md §3）。
      // `format_time` 的第 4 个参数是**可选**的时区偏移（东正西负），
      // 不给就用默认规则（真时钟本机时区、假时钟 UTC）。
      const size_t want = name == "sleep_seconds" ? 2 : (name == "format_time" ? 3 : 1);
      const bool optionalTail = name == "format_time" && argc == want + 1;
      if (argc != want && !optionalTail) {
        // `format_time` 有一个可选尾参，提示要写清「3 或 4」，不能只说 3。
        const std::string expect = name == "format_time"
            ? std::to_string(want) + " 或 " + std::to_string(want + 1)
            : std::to_string(want);
        throw impl.err(DiagCode::WrongArgCount,
                       name + " 需要 " + expect + " 个参数，给了 " +
                           std::to_string(argc) + " 个",
                       e.line);
      }
      const Ty clockType = implInfer(impl, e.argAt(0), scope);
      if (!clockType.isCapability() || clockType.displayName() != "Clock")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Clock 能力，给的是 " +
                           clockType.displayName(),
                       e.line);
      for (size_t i = 1; i < argc; ++i) implInfer(impl, e.argAt(i), scope);
      if (name == "sleep_seconds") {
        if (implInfer(impl, e.argAt(1), scope).kind != Ty::Int)
          throw impl.err(DiagCode::ArgTypeMismatch, "sleep_seconds 的秒数需要 Int", e.line);
        // 返回睡醒之后的读数（Unix 秒），不是 Unit：语言没有语句位置的 Unit 调用，
        // 返回 Unit 的话 `sleep` 只能当尾部表达式用（runtime/clock.h 有完整理由）。
        result = Ty(Ty::Int);
      } else if (name == "format_time") {
        if (implInfer(impl, e.argAt(1), scope).kind != Ty::Int)
          throw impl.err(DiagCode::ArgTypeMismatch, "format_time 的时刻需要 Int（Unix 秒）",
                         e.line);
        const Ty textType(Ty::Text);
        if (implInfer(impl, e.argAt(2), scope, &textType).kind != Ty::Text)
          throw impl.err(DiagCode::ArgTypeMismatch, "format_time 的格式串需要 Text", e.line);
        if (argc > 3 && implInfer(impl, e.argAt(3), scope).kind != Ty::Int)
          throw impl.err(DiagCode::ArgTypeMismatch,
                         "format_time 的时区偏移需要 Int（秒，东正西负）", e.line);
        result = Ty::result(Ty(Ty::Text), Ty::variant(builtinEnumName(impl, "TimeError"), ""));
      } else {
        result = Ty(Ty::Int);
      }
      return true;
    }
    if (name == "read_line") {
      // `read_line(in: Console) -> Option<Text>`：输入结束是 `None`，
      // 空行是 `Some("")` —— 这两个必须分开。
      if (argc != 1)
        throw impl.err(DiagCode::WrongArgCount, "read_line 需要 1 个参数", e.line);
      for (size_t i = 0; i < argc; ++i) implInfer(impl, e.argAt(i), scope);
      result = Ty::option(Ty(Ty::Text));
      return true;
    }
    if (name == "eprintln") {
      // `eprintln(out: Console, text: Text) -> Unit`：和 `println` 一样，
      // 只是目标流是 stderr。`Console` 一个能力同时管 stdout 和 stderr，
      // 所以不新增能力名。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "eprintln 需要 2 个参数", e.line);
      const Ty textType(Ty::Text);
      for (size_t i = 0; i < argc; ++i) {
        const Ty arg = implInfer(impl, e.argAt(i), scope);
        rejectPrintedResource(impl, arg, e.line);
        rejectPrintedHandle(impl, arg, e.line);
      }
      result = Ty(Ty::Unit);
      return true;
    }
    for (size_t i = 0; i < argc; ++i) {
      const Ty arg = implInfer(impl, e.argAt(i), scope);
      rejectPrintedResource(impl, arg, e.line);
      rejectPrintedHandle(impl, arg, e.line);
      // 6.1 规则十：句柄不能打印 —— 打印它会暴露对象身份（I7）。
      if (containsTaskResource(arg)) {
        throw impl.err(DiagCode::ResourceEscapes,
                       "任务句柄不能打印", e.line)
            .withHint("先 join 出结果，打印那个值");
      }
    }
    result = Ty(Ty::Unit);
    return true;
  return false;
}

}  // namespace thesis::types_detail
