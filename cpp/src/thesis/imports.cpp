#include "thesis/imports.h"
#include "thesis/sized_types.h"

#include "thesis/numeric_builtins.h"
#include "thesis/service_builtins.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "thesis/collections.h"
#include "thesis/types_example_names.h"

namespace thesis {
namespace fs = std::filesystem;

const std::vector<std::string> &builtinTypeNames() {
  // 内建具名类型 + 能力名。`Map` / `Set` 也在这里，但它们在 `type()` 里由
  // `Ty::isCollectionName` 单独判（两者都要类型实参，不能走「基础类型」那条分支）。
  // 这张表同时是 specs/reserved-words.md §5 的机器镜像。
  static const std::vector<std::string> names = {
      "Unit",   "Int",   "Float", "Bool",     "Text",  "Path",    "Bytes",
      "Result", "Option", "List", "Map",      "Set",   "Fn",      "Decimal",
      "BigInt", "FloatArray",     "Task",     "Channel", "Console",  "Fs",    "Env",     "Clock",
      "Net",    "Process",        "Foreign",
      // ROADMAP 6.2：两个资源句柄类型（specs/net-design.md §1）。
      "Listener", "Connection",
      // specs/foreign-handle-design.md：C 侧不透明句柄。
      "ForeignHandle",
      // 流式文件 I/O 的两个文件句柄（和 `Listener` / `Connection` 同属资源）。
      "FileReader", "FileWriter",
      // 定宽的整数与浮点（`sized_types.h` 是它们的唯一来源）。
      "I8", "U8", "I32", "U32", "I64", "U64", "F32"};
  return names;
}

namespace {

/// `type()` 里的「基础类型」判定：除 `Map` / `Set` 之外的具名类型（含能力名）。
/// 和 `builtinTypeNames()` 同源，所以加一个内建类型只改一处。
bool isBuiltinType(const std::string &name) {
  for (const std::string &builtin : builtinTypeNames()) {
    if (builtin == name && builtin != "Map" && builtin != "Set") return true;
  }
  return false;
}

struct Symbol { std::string name; Decl::Kind kind; size_t module; };
using Names = std::map<std::string, Symbol>;
using Aliases = std::map<std::string, Names>;

ThesisError error(DiagCode code, const std::string &message, size_t line,
                  const std::string &file) {
  return ThesisError(message).withCode(code).at(line, 1).withFile(file);
}

void bindName(Names &names, const std::string &name, const Symbol &symbol, size_t line,
              const std::string &file) {
  auto it = names.find(name);
  if (it != names.end() && it->second.module != symbol.module)
    throw error(DiagCode::DuplicateName, "名字 " + name + " 重复定义", line, file);
  names[name] = symbol;
}

/// 把导入的名字并进顶层表。
///
/// 和 `bindName` 分开是因为修法不同:本文件里写了两遍同一个名字(T0301)要改名字;
/// 导入带来的冲突(T0442)要加 `as` 别名或者用导入列表挑名字,本文件那一份
/// 往往是对的。两个文件各有一个 `half` 时,调用点分不清说的是哪一个 —— 那正是
/// T0442 说明里描述的场景,所以这里报它而不是笼统的「重复定义」。
void bindImported(Names &names, const std::string &name, const Symbol &symbol, size_t line,
                  const std::string &file) {
  auto it = names.find(name);
  if (it != names.end() && it->second.module != symbol.module)
    throw error(DiagCode::ImportDuplicate, "导入的名字 " + name + " 和已有的名字冲突", line, file)
        .withHint("给 import 加 `as 别名`，或者用导入列表只拿需要的名字");
  names[name] = symbol;
}

const std::set<std::string> &builtinNameSet() {
  static const std::set<std::string> names = [] {
    std::set<std::string> all = {"println", "fs_read", "fs_read_bytes", "fs_write", "fs_append",
      "fs_list", "fs_exists", "read_line", "eprintln",
      // 流式文件 I/O（文件句柄）：打开/读块/读行/写块/关闭 + 三个文件系统变更。
      "fs_open_read", "fs_open_write", "fs_open_append", "fs_read_chunk", "fs_read_line",
      "fs_write_bytes", "fs_close", "fs_remove", "fs_rename", "fs_mkdir", "fs_stat",
      "Ok", "Err", "Some", "None", "none", "len",
      "list_get", "list_append", "list_set", "path_join", "path_name", "env_get",
      // ROADMAP 2.5：列表与映射的读侧算法。
      "list_slice", "list_concat", "list_reverse", "list_sort", "list_sort_by", "list_has",
      "map_keys", "map_values",
      "text_len", "text_slice", "text_contains", "text_from_int", "text_to_int", "text_lines",
      // ROADMAP 2.4：文本算法。
      "text_split", "text_join", "text_trim", "text_starts_with", "text_ends_with",
      "text_find", "text_replace", "text_upper", "text_lower", "text_chars",
      "text_bytes", "text_from_bytes", "text_from_bytes_range", "bytes_from_list",
      // 位运算（没有运算符，见 `bit_builtins.h`）。
      "int_and", "int_or", "int_xor", "int_not", "int_shl", "int_shr",
      // ROADMAP 2.6：Bytes 上的按字节访问。
      "bytes_at", "bytes_slice", "text_from_codepoint",
      // 正则三内建（**纯**内建，不进 `isIoBuiltinName`：它们只读两个 Text）。
      // 引擎是自写的 Thompson + Pike VM，保证线性时间（见 runtime/regex.h）。
      "regex_match", "regex_find", "regex_replace",
      // P0-3：`derive Json` 的解码内建。编码走生成的 trait 方法 `Json.encode`。
      "json_decode",
      "float_from_int", "int_from_float", "text_from_float", "text_to_float",
      // ROADMAP 7.4：三个数值类型的全部内建。名单的唯一来源是
      // `numeric_builtins.h` —— 这里用 `isNumericBuiltinName` 查，不再抄一遍，
      // 否则「加了一个内建但漏了导入判定」这种错一定会发生。
      // 假能力构造器：它们是内建，不是用户函数（specs/capability-design.md §1）。
      // `fake_foreign` 是 4.1 加的：外部函数的例子要传一个 `Foreign`，它是唯一来源。
      // `fake_process` / `fake_process_result` 是 4.5 加的（子进程的假能力）。
      "fake_console", "fake_console_input", "fake_fs", "fake_fs_file", "fake_fs_bytes",
      "fake_env", "fake_clock",
      "fake_foreign", "fake_process", "fake_process_result",
      // ROADMAP 4.5：子进程（要 `Process` 能力，名字由 `isIoBuiltinName` 那张表管）。
      "run_process",
      // ROADMAP 4.5：时钟（要 `Clock` 能力）。`fake_clock` 上面已经有了。
      "now_seconds", "now_millis", "sleep_seconds", "format_time",
      // ROADMAP 7.6：路径匹配（**纯**内建，不进 `isIoBuiltinName`：它只比较两个
      // Text）与假 `Env` 的预置器。`env_get` 上面已经有了，7.6 只改它的签名。
      "path_match", "fake_env_var",
      // ROADMAP 6.7：磁带重放构造器。它们**是** I/O（读磁带），所以也出现在
      // `isIoBuiltinName` 那张表里；这里只负责「名字是内建，不是用户函数」。
      "replay_fs", "replay_console",
      // ROADMAP 6.2：网络。七个要 `Net` 能力的内建，加上四个假 `Net` 构造器
      // （名字的语义在 specs/net-design.md §2/§4）。
      "net_listen", "net_local_port", "net_accept", "net_connect", "net_send",
      "net_recv", "net_close",
      "fake_net", "fake_net_incoming", "fake_net_listener", "fake_net_connection",
      // 6.2 的 HTTP 客户端（specs/stdlib2-design.md §4）：两个请求内建要 `Net`
      // 能力（也在 `isIoBuiltinName` 那张表里），外加假网络的第三个构造器
      // `fake_net_response`。
      "http_get", "http_post", "fake_net_response", "http_serve", "http_serve_with_fs", "http_serve_tls", "http_serve_tls_with_fs",
      // 6.1：结构化并发的两个内建（`spawn` 是关键字，不在这张表里）。
      "join", "join_until",
      // 并发 B 期切片：有界通道的四个内建（specs/concurrency-syntax-design.md
      // §1.2 / §1.3 规则七到九）。它们不是关键字，用户同名函数优先。
      "channel", "send", "recv", "close"};
    // 定宽类型的 14 个转换内建：名字由 `sized_types.h` 生成，不在这里手写。
    for (const std::string &name : sizedConversionNames()) all.insert(name);
    return all;
  }();
  return names;
}

bool builtin(const std::string &name) {
  return builtinNameSet().count(name) || collectionBuiltin(name) || isNumericBuiltinName(name) || isServiceBuiltinName(name);
}

struct Resolver {
  const Names &names;
  const Aliases &aliases;
  std::string file;

  Symbol lookup(const std::string &name, size_t line, DiagCode code) const {
    const size_t dot = name.find('.');
    if (dot != std::string::npos) {
      auto a = aliases.find(name.substr(0, dot));
      if (a != aliases.end()) {
        auto s = a->second.find(name.substr(dot + 1));
        if (s != a->second.end()) return s->second;
        throw error(DiagCode::ImportUnknownName, "模块没有导出的名字: " + name, line, file);
      }
    }
    auto it = names.find(name);
    if (it != names.end()) return it->second;
    const std::string prefix = code == DiagCode::UnknownFunction ? "没有定义的函数 " :
        code == DiagCode::UnknownTypeName ? "没有定义的类型名 " :
        code == DiagCode::UnknownType ? "不认识的类型 " : "没有定义的名字 ";
    if (removedCollectionBuiltin(name))
      throw error(code, prefix + name, line, file).withHint("1.8只留下List、Map、Set；使用 map_new/set_new 和 map_has/set_has");
    throw error(code, prefix + name, line, file);
  }

  mutable std::set<std::string> typeParameters;
  void type(TypeRef &t) const {
    if (typeParameters.count(t.name)) {
      if (!t.args.empty() || !t.ret.empty())
        throw error(DiagCode::TypeArgMismatch, "类型参数不能带类型实参：" + t.name, t.line, file)
            .withHint("类型参数只能单独写；实参写在调用处的 ::<…> 里");
      return;
    }
    if (removedCollectionType(t.name) && !names.count(t.name))
      throw error(DiagCode::UnknownType, "集合类型已删除：" + t.name, t.line, file)
          .withHint("1.8只留下List、Map、Set");
    if (t.name == "Iterator" && !names.count(t.name))
      throw error(DiagCode::UnknownType, "Iterator 已删除", t.line, file)
          .withHint("1.9 删除了迭代器和组合子；遍历用 for");
    // 内建类型名的唯一来源是 `builtinTypeNames()`（见文件头）：它同时是
    // specs/reserved-words.md §5 的机器镜像。`Map` / `Set` 不参与这条分支，
    // 它们由 `Ty::isCollectionName` 单独判。
    // List 的类型参数个数有自己的一条码（T0444）：它说的是「`List` 只收一个元素
    // 类型」这件事，而不是「这个位置的实参类型不对」。两者混用会让读者以为
    // 元素类型写对了、只是位置不对。Option 没有这条码，仍然报 T0414。
    if (t.name == "List" && t.args.size() != 1)
      throw error(DiagCode::ListArity, "List 需要一个元素类型：List<Int>", t.line, file)
          .withHint("写成 List<元素类型>；`List` 只收一个类型参数");
    if (t.name == "Option" && t.args.size() != 1)
      throw error(DiagCode::ArgTypeMismatch, "Option 需要一个类型参数", t.line, file);
    if (t.name == "Result" && t.args.size() != 2) throw error(DiagCode::ResultArity, "Result 需要两个类型参数", t.line, file);
    if (t.name == "Task" && t.args.size() != 1)
      throw error(DiagCode::ArgTypeMismatch, "Task 需要一个类型参数：Task<Int>", t.line, file)
          .withHint("Task<T> 的 T 就是被 spawn 的那次调用的返回类型，join 之后拿到的就是它");
    // 并发 B 期切片：`Channel<T>` 恰好一个元素类型。容量不在这里（它是
    // `channel(...)` 的实参），类型上只有元素。
    if (t.name == "Channel" && t.args.size() != 1)
      throw error(DiagCode::ArgTypeMismatch,
                  "Channel 需要一个元素类型：Channel<Text>", t.line, file)
          .withHint("写成 `let jobs: Channel<Text> = channel(16)`，或者 "
                    "`let jobs = channel::<Text>(16)`");
    if (t.name == "Fn" && t.ret.size() != 1) throw error(DiagCode::FnTypeArity, "Fn 需要返回类型", t.line, file);
    if (isBuiltinType(t.name) && t.name != "List" && t.name != "Option" &&
        t.name != "Result" && t.name != "Fn" && t.name != "Task" &&
        t.name != "Channel" && !t.args.empty())
      throw error(DiagCode::ArgTypeMismatch, "基础类型 " + t.name + " 不能带类型实参", t.line, file)
          .withHint("Int / Bool / Text / Unit / Float / Path 都是单个类型，没有参数");
    // 6.4 派生：`Eq` / `Show` 的 trait 由编译器按 `derive` 生成，导入层查不到
    // 声明（生成发生在合并之后）。名字原样留给类型层；没有 derive 也没有手写
    // trait 时，`prepareTraits` 会报「没有这个 trait 约束」。
    if ((t.name == "Eq" || t.name == "Show" || t.name == "Json") && !names.count(t.name)) return;
    // P0-3：`JsonDecodeError` 由 parser 按需合成，导入层查不到声明。
    if (t.name == "JsonDecodeError" && !names.count(t.name)) return;
    if (typeParameters.count(t.name)) { for (auto &a : t.args) type(a); return; }
    // 元组类型：`(A, B)` 在类型层是 `Tuple<A, B>`，没有对应声明。
    if (t.name == "Tuple") { for (auto &a : t.args) type(a); return; }
    if (names.count(t.name) || (!isBuiltinType(t.name) && !Ty::isCollectionName(t.name))) {
      Symbol s = lookup(t.name, t.line, DiagCode::UnknownType);
      if (s.kind == Decl::Trait)
        throw error(DiagCode::UnknownType, "不支持动态 trait 对象：" + t.name, t.line, file)
            .withHint("trait 只做静态分发：写 fn f<T: " + t.name + ">(x: T)，或者直接用实现类型");
      if (s.kind != Decl::Enum) throw error(DiagCode::UnknownType, "不认识的类型 " + t.name, t.line, file);
      t.name = s.name;
    }
    for (auto &a : t.args) type(a);
    for (auto &r : t.ret) type(r);
  }

  void expr(Expr &e, std::set<std::string> locals, bool callee = false,
            bool expected = false) const {
    for (auto &t : e.typeArgs) type(t);
    if ((e.kind == ExprKind::Field || e.kind == ExprKind::Proj) &&
        e.children[0].kind == ExprKind::Ident) {
      const std::string base = e.children[0].text;
      const bool constantBase = expected && names.count(base) && names.at(base).kind == Decl::Const;
      const auto alias = aliases.find(base);
      const bool constantAlias = expected && alias != aliases.end() &&
          alias->second.count(e.text) && alias->second.at(e.text).kind == Decl::Const;
      if (locals.count(base) && !constantBase && !constantAlias) {
        e.kind = ExprKind::Proj;
        expr(e.children[0], locals, false, expected);
        return;
      }
      auto a = aliases.find(base);
      if (a != aliases.end()) {
        Symbol s = lookup(base + "." + e.text, e.line, DiagCode::ImportUnknownName);
        e.sourceText = base + "." + e.text;
        e.kind = ExprKind::Ident;
        e.text = s.name;
        e.children.clear();
        return;
      }
      // `Result` / `Option` 是内建的枚举：没有声明可查，原样留给类型层。
      // 只有 `Option` 有豁免时，被 import 的库文件里写 `Result.Ok(x)` 会报
      // 「没有定义的类型名 Result」—— 单个文件的解析不走这条路径（2.6 的 JSON
      // 库是第一个撞到它的程序）。
      if ((base == "Option" || base == "Result") && !names.count(base)) return;
      // P0-3：`JsonDecodeError` 是合成枚举（parser 按需注入），和上面两个同样
      // 没有「本文件声明」可查；名字原样留给类型层。
      if (base == "JsonDecodeError" && !names.count(base)) return;
      // 6.4 派生：`Eq.equal(…)` / `Show.show(…)` 里作为 trait 名出现的 Eq / Show
      // 没有声明可查（编译器在合并之后才生成），原样留给类型层做静态分发。
      // P0-3 的 `Json.encode(…)` 同理。
      if ((base == "Eq" || base == "Show" || base == "Json") && !names.count(base)) return;
      Symbol s = lookup(base, e.line, DiagCode::UnknownTypeName);
      if (s.kind != Decl::Enum && s.kind != Decl::Const && s.kind != Decl::Trait)
        throw error(DiagCode::UnknownTypeName, "没有定义的类型名 " + base, e.line, file);
      e.children[0].sourceText = base;
      e.children[0].text = s.name;
      e.kind = s.kind == Decl::Const ? ExprKind::Proj : ExprKind::Field;
      return;
    }
    if (e.kind == ExprKind::Ident && (e.text == "None" || e.text == "none") &&
        !locals.count(e.text) && !names.count(e.text)) return;
    if (e.kind == ExprKind::Ident || e.kind == ExprKind::Assign) {
      const bool globalConstant = expected && names.count(e.text) && names.at(e.text).kind == Decl::Const;
      if ((globalConstant || !locals.count(e.text)) &&
          !(callee && builtin(e.text) && !names.count(e.text))) {
        Symbol s = lookup(e.text, e.line, callee ? DiagCode::UnknownFunction : DiagCode::UnknownName);
        e.sourceText = e.text;
        e.text = s.name;
      }
    }
    if (e.kind == ExprKind::Closure) {
      for (auto &p : e.closureParams) { type(p.ty); locals.insert(p.name); }
    }
    if (e.kind == ExprKind::Block) {
      for (auto &c : e.children) {
        expr(c, locals, false, expected);
        if (c.kind == ExprKind::Bind) locals.insert(c.text);
      }
      return;
    }
    if (e.kind == ExprKind::For) {
      expr(e.children[0], locals, false, expected);
      expr(e.children[1], locals, false, expected);
      locals.insert(e.text);
      if (!e.forValueName.empty()) locals.insert(e.forValueName);
      expr(e.children[2], locals, false, expected);
      return;
    }
    if (e.kind == ExprKind::Match) {
      expr(e.children[0], locals, false, expected);
      for (size_t i = 0; i < e.matchArms.size(); ++i) {
        auto &arm = e.matchArms[i];
        // `Option` / `Result` 是内建的两支枚举:没有声明可查,名字原样留给类型层。
        // `Result` / `Option` 是内建的两支枚举，永远没有声明可查 —— 不设例外就
        // 会在库文件里把 `Result.Ok(…)` 的臂当成未知类型名。
        const bool builtinEnum = arm.enumName == "Option" || arm.enumName == "Result" ||
                                 arm.enumName == "JsonDecodeError";
        if (!arm.isOtherwise && !builtinEnum)
          arm.enumName = lookup(arm.enumName, arm.line, DiagCode::UnknownTypeName).name;
        auto inner = locals;
        inner.insert(arm.binders.begin(), arm.binders.end());
        expr(e.children[i + 1], inner, false, expected);
      }
      return;
    }
    for (size_t i = 0; i < e.children.size(); ++i)
      expr(e.children[i], locals, e.kind == ExprKind::Call && i == 0, expected);
    // m.E.V initially parses as Proj(Field(m,E),V); E resolves to a canonical Ident.
    if (e.kind == ExprKind::Proj && e.children[0].kind == ExprKind::Ident &&
        !e.children[0].sourceText.empty()) {
      const std::string &base = e.children[0].sourceText;
      // `Result` / `Option` 是内建的两支枚举：没有声明可查，构造与模式都原样留给类型层。
      // 不豁免的话，**被 import 的库文件**里一写 `Result.Ok(x)` 就报「没有定义的类型名
      // Result」—— 单个文件不走这条重写路径，所以只有库会撞上（2.6 的 JSON 库第一个撞到）。
      const bool builtinEnum = base == "Result" || base == "Option";
      if (builtinEnum || lookup(base, e.line, DiagCode::UnknownTypeName).kind == Decl::Enum ||
          lookup(base, e.line, DiagCode::UnknownTypeName).kind == Decl::Trait)
        e.kind = ExprKind::Field;
    }
  }

  void decl(Decl &d, const std::set<std::string> &outer = {}) const {
    typeParameters = outer;
    if (d.kind == Decl::Trait) {
      typeParameters.insert("Self");
      for (auto &m : d.tr.methods) {
        for (auto &p : m.params) type(p.ty);
        type(m.ret);
      }
      return;
    }
    if (d.kind == Decl::Implementation) {
      auto &im = d.implementation;
      // `impl<T> Trait for List<T>`：类型参数先进入作用域，`target` 与方法签名
      // 里的 `T` 才是个已知名字。泛型 impl 的约束同样在这里解析。
      for (const auto &parameter : im.typeParams)
        typeParameters.insert(parameter.name);
      for (const auto &parameter : im.typeParams)
        for (const auto &constraint : parameter.constraints) {
          if ((constraint.name == "Eq" || constraint.name == "Show" ||
               constraint.name == "Json") && !names.count(constraint.name))
            continue;
          const auto bound = lookup(constraint.name, constraint.line, DiagCode::UnknownType);
          if (bound.kind != Decl::Trait || !constraint.args.empty() ||
              !constraint.ret.empty())
            throw error(DiagCode::TypeArgMismatch,
                        "约束必须是本文件声明的非泛型 trait：" + constraint.name,
                        constraint.line, file)
                .withHint("约束只能是 trait 名，而且不能带类型实参");
        }
      const auto symbol = lookup(im.trait.name, im.line, DiagCode::UnknownType);
      if (symbol.kind != Decl::Trait || !im.trait.args.empty())
        throw error(DiagCode::TypeArgMismatch, "impl 的 trait 必须是本文件声明的非泛型 trait：" + im.trait.name, im.line, file)
            .withHint("检查 trait 名字；泛型 trait 不支持");
      im.trait.name = symbol.name;
      type(im.target);
      // 方法体按 `Decl::Fn` 递归解析，而那条路径会清空类型参数表；外层是
      // 泛型 impl 时要把 `T` 续进去，否则方法签名里的 `T` 又变成未知名字。
      const auto outerParams = typeParameters;
      for (auto &m : im.methods) {
        typeParameters = outerParams;
        auto examples = std::move(m.examples);
        Decl method; method.fn = m; decl(method, outerParams); m = std::move(method.fn);
        for (auto &example : examples) {
          for (size_t i = 0; i < example.call.argCount(); ++i) expr(example.call.argAt(i), {});
          expr(example.expected, example_detail::runtimeNames(m), false, true);
        }
        m.examples = std::move(examples);
      }
      return;
    }
    const auto &params = d.kind == Decl::Fn ? d.fn.typeParams : d.en.typeParams;
    for (const auto &p : params) {
      if (!typeParameters.insert(p.name).second)
        throw error(DiagCode::DuplicateName, "类型参数 " + p.name + " 声明了两次", d.line(), file)
            .withHint("每个类型参数只能出现一次；删掉重复的名字");
    }
    auto &binders = d.kind == Decl::Fn ? d.fn.typeParams : d.en.typeParams;
    for (auto &p : binders) for (auto &c : p.constraints) {
      // 6.4 派生：`T: Eq` / `T: Show` 的 trait 由编译器在合并之后按 derive 生成，
      // 导入层查不到声明。名字原样留给 `prepareTraits`：真的没有 derive 也没有
      // 手写 trait 时，那里会报「没有这个 trait 约束」。
      if ((c.name == "Eq" || c.name == "Show" || c.name == "Json") && !names.count(c.name)) continue;
      const auto s = lookup(c.name, c.line, DiagCode::UnknownType);
      if (s.kind != Decl::Trait || !c.args.empty() || !c.ret.empty())
        throw error(DiagCode::TypeArgMismatch, "约束必须是本文件声明的非泛型 trait：" + c.name, c.line, file)
            .withHint("约束只能是 trait 名，而且不能带类型实参");
      c.name = s.name;
    }
    if (d.kind == Decl::Enum) {
      for (auto &v : d.en.variants) for (auto &p : v.params) {
        type(p.ty);
        if (p.hasDefault) expr(p.defaultExpr, {});
      }
      return;
    }
    if (d.kind == Decl::Const) {
      if (d.co.hasAnno) type(d.co.anno);
      expr(d.co.value, {});
      return;
    }
    auto &f = d.fn;
    std::set<std::string> locals;
    for (auto &p : f.params) { type(p.ty); locals.insert(p.name); }
    if (f.hasRet) type(f.ret);
    for (auto &p : f.params) if (p.hasDefault) expr(p.defaultExpr, locals);
    for (auto &ex : f.examples) {
      expr(ex.call, locals);
      expr(ex.expected, example_detail::runtimeNames(f), false, true);
    }
    for (auto &s : f.prelude) {
      if (s.hasAnno) type(s.anno);
      expr(s.expr, locals);
      if (s.isBinding()) {
        for (const std::string &name : s.tupleNames) locals.insert(name);
        if (s.tupleNames.empty()) locals.insert(s.name);
      }
    }
    for (auto &c : f.clauses) { expr(c.cond, locals); expr(c.body, locals); }
  }
};

/// 产物里嵌的那个源路径：**相对项目根**，和构建目录无关。
///
/// 为什么需要它：IR 里那些 `@.raw.*` 会被链进 exe（陷阱位置、调用链帧、FFI
/// 入口帧、闭包帧共用同一个字符串常量）。用它原来的 `Program.file`（调用者
/// 传进来的绝对/相对路径）时，同一份源码在两个 checkout 路径下会链出两个
/// **字节不同**的 exe —— 内容一样，只有这串路径不一样。
///
/// 取舍（specs 没写、「可复现」优先）：诊断（`Error.file`）继续用调用者给的
/// 路径，人照着能打开文件；只有**产物里**那一份换成相对项目根的形式。单文件
/// 脚本没有项目根，退回文件名（basename）—— 换个 checkout 路径产物仍一致，
/// 代价是运行期错误里看到的是文件名而不是绝对路径。
///
/// 分隔符统一成 `/`（`generic_string`）：这样 Windows 上嵌进去的也是同一串
/// 字节，产物连「构建平台的分隔符习惯」都不带。
std::string emittedSourcePath(const fs::path &entry, const fs::path &root) {
  if (!root.empty()) {
    const fs::path relative = entry.lexically_relative(root);
    bool escapes = relative.empty() || relative.has_root_path();
    for (const fs::path &part : relative) {
      if (part == "..") { escapes = true; break; }
    }
    if (!escapes) return relative.generic_string();
  }
  return entry.filename().string();
}

/// `target` 是不是在 `root` 里面（含 root 本身）。两边都应当是 canonical 路径。
bool insideRoot(const fs::path &target, const fs::path &root) {
  if (root.empty()) return true;  // 没有工作区概念：单文件脚本，交给调用点决定
  const fs::path relative = target.lexically_relative(root);
  if (relative.empty() || relative.has_root_path()) return false;
  for (const fs::path &part : relative)
    if (part == "..") return false;
  return true;
}

/// 在入口包根**或任一**依赖包根里面。
///
/// 依赖包的源码是从 `.thesis/packages/<hash>/` 取出来的，与入口包不在同一棵树里，
/// 所以「不能离开入口包根」这条判据会把它们全挡掉。放开到「不能离开某个已知的
/// 包根」既保住越界检查（仍然到不了 `/etc`），又让依赖可被 import。
bool insideAnyRoot(const fs::path &target, const fs::path &root,
                   const std::vector<fs::path> &shared) {
  if (insideRoot(target, root)) return true;
  for (const fs::path &extra : shared)
    if (!extra.empty() && insideRoot(target, extra)) return true;
  return false;
}

struct Loader {
  Program program;
  /// 工作区根：`..` 只能在这个范围里向上走。空表示没有任何根（单文件脚本）。
  fs::path root;
  /// 额外的允许范围：`[dependencies]` 解析出来的包根（见 `insideAnyRoot`）。
  std::vector<fs::path> sharedRoots;
  std::vector<Warning> warnings;
  std::map<fs::path, Names> loaded;
  std::vector<fs::path> chain;
  Names packages;
  size_t nextId = 0;
  /// 每个模块声明的 `namespace`（完整路径，空表示没有）。导入方按它起默认前缀。
  std::map<fs::path, std::string> nsOf;

  Names expandImports(const fs::path &file, bool packageEntry = false, bool executableEntry = false,
                      size_t line = 0, std::string *nsOut = nullptr) {
    std::error_code ec;
    const fs::path canon = fs::weakly_canonical(file, ec);
    if (ec) throw ThesisError("无法解析导入路径: " + file.string());
    auto cached = loaded.find(canon);
    if (cached != loaded.end()) {
      if (nsOut != nullptr) *nsOut = nsOf[canon];
      return cached->second;
    }
    if (chain.size() >= 64 || nextId >= 256)
      throw ThesisError("模块导入超过限制（深度 64，模块数 256）")
          .withCode(DiagCode::ResourceLimit)
          .withFile(file.generic_string())
          .at(line != 0 ? line : 1, 1)
          .withHint("导入链太深；把公共部分抽成一个模块，别互相串成一长串");
    const size_t moduleId = nextId++;
    const std::string prefix = "$m" + std::to_string(moduleId) + "$";
    chain.push_back(canon);
    std::ifstream in(file, std::ios::binary);
    if (!in) throw ThesisError("读不了文件:打开 " + file.string() + " 失败").withFile(file.generic_string());
    std::ostringstream buf; buf << in.rdbuf();
    Compiled self = compileFrontend(buf.str(), file.generic_string());
    nsOf[canon] = self.program.ns;
    if (nsOut != nullptr) *nsOut = self.program.ns;
    warnings.insert(warnings.end(), self.warnings.begin(), self.warnings.end());
    const bool explicitExports = std::any_of(self.program.decls.begin(), self.program.decls.end(),
        [](const Decl &d) { return d.isPublic; });
    Names own, visible = packageEntry ? packages : Names{}, exports;
    Aliases aliases;
    for (auto &d : self.program.decls) {
      if (d.kind == Decl::Import) continue;
      const std::string name = d.name();
      // `extern fn` 永远算「导出」：它不可能被别的模块 import（C 符号由链接器
      // 解析，不经过导入层），所以它不需要模块前缀。漏掉这一条时，一个文件里
      // 只要出现任意一个 `pub`，它自己的 `extern fn` 就会被加上 `$mN$` 前缀，
      // 而发射层的 `externalFns_` 用的是同一个名字 —— 调用点随即报
      // 「没有定义的函数 $m0$db_create」。实测踩过（examples/db.ths）。
      const bool exported = d.kind != Decl::Implementation &&
          (d.kind == Decl::External || !explicitExports || d.isPublic);
      // ponytail: keep package-entry exports' legacy LLVM names; local imports use canonical IDs.
      const Symbol s{packageEntry && exported ? name : prefix + name, d.kind, moduleId};
      bindName(visible, name, s, d.line(), file.string());
      own.emplace(name, s);
      if (executableEntry && d.kind == Decl::Fn && name == "main") program.entryFunction = s.name;
      if (exported) exports.emplace(name, s);
    }
    for (const auto &d : self.program.decls) {
      if (d.kind != Decl::Import) continue;
      const auto &im = d.im;
      const fs::path importPath(im.path);
      // 绝对路径与盘符一律拒绝；`..` 允许，但要由下面的工作区检查兜住。
      if (importPath.has_root_path() || im.path.find(':') != std::string::npos)
        throw ThesisError("导入路径越界: " + im.path).at(im.line, 1).withFile(file.string());
      const fs::path target = file.parent_path() / (im.path + ".ths");
      const fs::path tcanon = fs::weakly_canonical(target, ec);
      if (ec) throw ThesisError("无法解析导入路径: " + target.string());
      // 越界判据从「不能离开当前目录」放宽成「不能离开工作区根」：包内
      // `src/main.ths` 引用 `../lib/util` 是正常的布局，离开包根才是越界。
      std::error_code rootEc;
      const fs::path canonicalRoot = root.empty() ? fs::path() : fs::weakly_canonical(root, rootEc);
      if (rootEc) throw ThesisError("无法解析工作区根: " + root.string());
      if (!insideAnyRoot(tcanon, canonicalRoot, sharedRoots))
        throw ThesisError("导入路径越界: " + im.path).at(im.line, 1).withFile(file.string())
            .withHint("`..` 只能在工作区根内部向上走；跨出包的根是越界");
      if (!fs::exists(tcanon))
        throw error(DiagCode::ImportNotFound, "导入的模块不存在:" + im.path, im.line, file.string())
            .withHint("`import build` 读的是同目录的 build.ths；向上写 import ../shared/lib");
      if (std::find(chain.begin(), chain.end(), tcanon) != chain.end())
        throw error(DiagCode::ImportCycle, "模块循环导入:" + im.path, im.line, file.string())
            .withHint("把两边共用的部分抽到第三个模块里，让它们都导入它");
      std::string subNs;
      Names sub = expandImports(target, false, false, im.line, &subNs), selected;
      if (im.names.empty()) selected = sub;
      for (const auto &name : im.names) {
        auto it = sub.find(name);
        if (it == sub.end())
          throw error(DiagCode::ImportUnknownName, "导入的名字不存在:" + name, im.line, file.string())
              .withHint(im.path + ".ths 里没有声明 " + name);
        selected.emplace(*it);
      }
      // 模块自己声明的 namespace 是导入方的默认前缀（specs/namespace-design.md §3）：
      // `as` 优先；选择导入（`(a, b)`）一律平铺，不套前缀。
      std::string bindAs = im.alias;
      if (bindAs.empty() && im.names.empty() && !subNs.empty())
        bindAs = subNs.substr(subNs.rfind('.') == std::string::npos ? 0 : subNs.rfind('.') + 1);
      if (!bindAs.empty()) {
        // 写没写 `as` 决定措辞：写了的叫别名，namespace 带出来的是模块自己的名字。
        const std::string what = im.alias.empty() ? "导入的名字 " : "导入的别名 ";
        if (visible.count(bindAs) || !aliases.emplace(bindAs, selected).second)
          throw error(DiagCode::ImportDuplicate, what + bindAs + " 和已有的名字冲突", im.line,
                      file.string())
              .withHint("换一个别名，或者删掉本文件里同名的声明");
      } else {
        for (const auto &s : selected) {
          if (aliases.count(s.first))
            throw error(DiagCode::ImportDuplicate,
                        "导入的名字 " + s.first + " 和已有的名字冲突", im.line, file.string())
                .withHint("给 import 加 `as 别名`，或者用导入列表只拿需要的名字");
          bindImported(visible, s.first, s.second, im.line, file.string());
          // Legacy modules retain their transitive, unqualified exports.
          if (!explicitExports) bindName(exports, s.first, s.second, im.line, file.string());
        }
      }
    }
    Resolver resolver{visible, aliases, file.string()};
    for (auto &d : self.program.decls) {
      if (d.kind == Decl::Import) continue;
      const auto s = own.at(d.name());
      const auto identity = canon.generic_string() + "#" + d.name();
      d.ownerFile = canon.generic_string();
      if (d.kind == Decl::Fn) d.fn.canonicalIdentity = identity;
      if (d.kind == Decl::Enum) d.en.canonicalIdentity = identity;
      resolver.decl(d);
      if (d.kind == Decl::Fn) {
        d.fn.sourceName = d.fn.name;
        // 内建错误类型的合成（types_call.cpp）要带上同一个模块前缀。
        d.fn.modulePrefix = s.name.size() > d.fn.name.size()
                                ? s.name.substr(0, s.name.size() - d.fn.name.size())
                                : std::string();
        d.fn.name = s.name;
      }
      else if (d.kind == Decl::Enum) d.en.name = s.name;
      else if (d.kind == Decl::Trait) { d.tr.canonicalIdentity = identity; d.tr.name = s.name; }
      else if (d.kind == Decl::Implementation) d.implementation.name = s.name;
      else d.co.name = s.name;
      program.decls.push_back(std::move(d));
    }
    chain.pop_back();
    loaded.emplace(canon, exports);
    return exports;
  }
};
}  // namespace

namespace {
/// 入口文件可能以相对路径出现，而 entries 已经做过 canonical 化；直接比较
/// path 在 macOS 上会把入口当成普通模块（前缀会改写函数名）。
bool sameFile(const fs::path &a, const fs::path &b) {
  std::error_code ec;
  if (fs::equivalent(a, b, ec) && !ec) return true;
  ec.clear();
  return fs::weakly_canonical(a, ec) == fs::weakly_canonical(b, ec) && !ec;
}
}  // namespace

Compiled loadImports(const std::vector<fs::path> &entries, const fs::path &entry,
                     const fs::path &root, const std::vector<fs::path> &sharedRoots) {
  Loader loader;
  loader.root = root;
  for (const fs::path &extra : sharedRoots) {
    std::error_code canonEc;
    const fs::path canon = fs::weakly_canonical(extra, canonEc);
    if (!canonEc) loader.sharedRoots.push_back(canon);
  }
  for (const auto &file : entries) {
    Names exports = loader.expandImports(file, true, sameFile(file, entry));
    for (const auto &s : exports) bindName(loader.packages, s.first, s.second, 1, file.string());
  }
  Compiled result;
  result.file = entry.string();
  result.program = std::move(loader.program);
  result.program.file = result.file;
  // 产物里嵌的是相对项目根的那一份（跨目录可复现）；诊断仍然用 `result.file`。
  result.program.emitFile = emittedSourcePath(entry, root);
  result.warnings = std::move(loader.warnings);
  std::ifstream in(entry, std::ios::binary);
  if (!in) throw ThesisError("读不了文件:打开 " + entry.string() + " 失败").withFile(result.file);
  std::ostringstream buf; buf << in.rdbuf();
  Compiled own = compileFrontend(buf.str(), result.file);
  result.lines = std::move(own.lines);
  result.tokens = std::move(own.tokens);
  return result;
}

std::vector<std::string> builtinNames() {
  std::set<std::string> all = builtinNameSet();
  for (const char *name : serviceBuiltinNames()) all.insert(name);
  for (const std::string &name : numericBuiltinNames()) all.insert(name);
  for (const std::string &name : collectionBuiltinNames()) all.insert(name);
  return std::vector<std::string>(all.begin(), all.end());
}
}  // namespace thesis
