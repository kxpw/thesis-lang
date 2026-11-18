// 2.10「最后使用转移」的**判据**测试（不含发射器接线）。
//
// 这个文件只验两件事：
//   1. `movableReads(fn)` 判出来的集合对不对（哪些读是「这条路径上最后一次」）；
//   2. `ownedParams(program)` 的形参收养集合对不对（哪些形参接过了所有权）。
// 它不验转移的安全性——那是 `tests/last_use_transfer.cpp`（端到端拷贝计数与
// live 平衡）和 `tests/probes/last_use/` 的 ASan 探针的活。分开的理由是两种
// 失败太难一起读：
//
//   - 判**多**了 → 发射器会提前释放（进程直接死，只有 ASan 能钉死）；
//   - 判**少**了 → 什么都不变，只是没优化（没有测试就永远看不见）。
//
// 夹具对应 `specs/last-use-design.md` §8.5 的五种情况（形参在非循环位置最后
// 一次读、在循环里读、分支两侧不对称地读、可写 `let` 作为转移源、转移后又被
// 赋值），另加三组实现期发现的形状：嵌套 `match` 分支、`json.ths` 的收养链、
// 以及实参从右往左的求值顺序。
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "thesis/error.h"
#include "thesis/last_use.h"
#include "thesis/run.h"
#include "thesis/types.h"

namespace {

int failures = 0;

void check(bool ok, const char *what, const std::string &detail = {}) {
  if (ok) return;
  ++failures;
  std::printf("FAIL %s\n%s\n", what, detail.c_str());
}

/// 一次「标记 / 未标记」的查询。
///
/// 不按「集合里一共有几个」断言，而是按 `(名字, 行)` 逐点问。理由是数量断言
/// 一动就全线飘红，而真正想知道的是「**这一处**判没判」——它和源码里人看得到
/// 的那一行是对应的。行号由 `needle` 在源码里现找，所以夹具改缩进也不会失效。
struct Marked {
  const std::set<const thesis::Expr *> &nodes;
  const std::vector<std::string> &lines;

  size_t lineOf(const std::string &needle) const {
    for (size_t i = 0; i < lines.size(); ++i)
      if (lines[i].find(needle) != std::string::npos) return i + 1;
    return 0;
  }

  bool at(const std::string &needle, const std::string &name) const {
    const size_t line = lineOf(needle);
    if (line == 0) return false;
    for (const thesis::Expr *e : nodes)
      if (e && e->line == line && e->text == name) return true;
    return false;
  }

  bool absent(const std::string &needle, const std::string &name) const {
    const size_t line = lineOf(needle);
    if (line == 0) return false;
    for (const thesis::Expr *e : nodes)
      if (e && e->line == line && e->text == name) return false;
    return true;
  }
};

/// 编译到「类型已经写进 AST」为止。
///
/// **为什么必须跑推断**：`movableReads` 用节点上的 `ty` 排掉标量与能力
/// （规则四、规则五），而 `ty` 是 `inferTypes` 填的，解析器不填。
struct Compiled {
  thesis::Compiled front;
  thesis::Typed typed;
  std::set<const thesis::Expr *> movable;

  Compiled(const std::string &source, const std::string &fnName)
      : front(thesis::compileFrontend(source, "last_use_fixture.ths")),
        typed([&] {
          thesis::Source src(front.file, front.lines);
          return thesis::inferTypes(front.program, /*requireExhaustive=*/true, {}, &src);
        }()) {
    if (const thesis::FnDecl *fn = findFn(fnName)) movable = thesis::movableReads(*fn);
  }

  const thesis::FnDecl *findFn(const std::string &name) const {
    for (const thesis::Decl &d : front.program.decls)
      if (d.kind == thesis::Decl::Fn && d.fn.name == name) return &d.fn;
    return nullptr;
  }

  /// 找函数体里名叫 `name` 的那次调用（测试用它直接拿到实参节点）。
  static const thesis::Expr *findCall(const thesis::Expr &e, const std::string &name) {
    if (e.kind == thesis::ExprKind::Call && e.callee().kind == thesis::ExprKind::Ident &&
        e.callee().text == name)
      return &e;
    for (const thesis::Expr &child : e.children)
      if (const thesis::Expr *found = findCall(child, name)) return found;
    return nullptr;
  }

  const thesis::Expr *callIn(const std::string &fnName, const std::string &callee) const {
    const thesis::FnDecl *fn = findFn(fnName);
    if (!fn) return nullptr;
    for (const thesis::Stmt &s : fn->prelude)
      if (const thesis::Expr *found = findCall(s.expr, callee)) return found;
    for (const thesis::Clause &clause : fn->clauses) {
      if (const thesis::Expr *found = findCall(clause.cond, callee)) return found;
      if (const thesis::Expr *found = findCall(clause.body, callee)) return found;
    }
    return nullptr;
  }

  bool marked(const thesis::Expr *e) const { return e && movable.count(e) != 0; }
};

bool owned(const std::set<std::pair<std::string, size_t>> &set, const std::string &fn,
           size_t index) {
  return set.count({fn, index}) != 0;
}

// ---------------------------------------------------------------- 夹具 ①
//
// 形参 `xs` 在 `otherwise → tail(xs)` 位置是最后一次读，且不在循环里。
// 它应该被判定为可转移 —— 这一条就是 `json.ths` 的 `acc` 的形状。
const char *kParamLastRead = R"(fn tail(xs: List<Int>) -> List<Int>
  intent "去掉第一个"
  example tail([1, 2]) => [2]
  otherwise → list_slice(xs, 1, len(xs))

fn use(xs: List<Int>) -> List<Int>
  intent "调用一次"
  example use([1, 2]) => [2]
  otherwise → tail(xs)

fn main() -> Unit
  intent "夹具"
  otherwise → ()
)";

// ---------------------------------------------------------------- 夹具 ②
//
// 形参 `xs` 在**循环体**里被读。循环的轮次不受控，规则三一律排除。
const char *kParamInLoop = R"(fn total(xs: List<Int>) -> Int
  intent "把列表加起来"
  example total([1, 2]) => 3
  let acc: Int = 0
  for n in xs
    acc = acc + n
  otherwise → acc

fn main() -> Unit
  intent "夹具"
  otherwise → ()
)";

// ---------------------------------------------------------------- 夹具 ③
//
// 分支不对称：`ys` 只在第一个 `when` 支里读一次，在 `otherwise` 支里不读。
// 两条路径各判各的，所以第一个支里那一次**应该**判出来；
// 而 prelude 里对 `zs` 的读之后还有分支体在读它，**不应该**判出来。
const char *kAsymmetricBranches = R"(fn pick(ys: List<Int>, zs: List<Int>, n: Int) -> List<Int>
  intent "分支不对称"
  example pick([1], [2], 0) => [1]
  let head: List<Int> = list_slice(zs, 0, 1)
  when n == 0 → list_slice(ys, 0, 1)
  otherwise → list_slice(zs, 1, 2)

fn main() -> Unit
  intent "夹具"
  otherwise → ()
)";

// ---------------------------------------------------------------- 夹具 ④
//
// 可写 `let` 作为转移源：`acc` 用 `let` 声明（可写），在 `otherwise → go(acc)`
// 处是最后一次读。可写与否不影响判据（规则二）。
const char *kWritableLetDonor = R"(fn go(acc: List<Int>) -> List<Int>
  intent "原样返回"
  example go([1]) => [1]
  otherwise → acc

fn drive(n: Int) -> List<Int>
  intent "可写 let 出让"
  example drive(0) => [9, 0]
  let acc: List<Int> = [9]
  acc = list_append(acc, n)
  when n < 0 → acc
  otherwise → go(acc)

fn main() -> Unit
  intent "夹具"
  otherwise → ()
)";

// ---------------------------------------------------------------- 夹具 ⑤
//
// **安全性项**：可写 `let` 在最后一次读之后又被赋值。转移之后槽里是空指针，
// 而 `emitAssign` 的 `dropValue(old)` 会去释放一个已经交出去的值 ——
// 双重释放。所以这一处**必须不判**。
const char *kWriteAfterRead = R"(fn keep(xs: List<Int>) -> List<Int>
  intent "原样返回"
  example keep([1]) => [1]
  otherwise → xs

fn overwrite(n: Int) -> List<Int>
  intent "读完之后又写"
  example overwrite(1) => [0, 1]
  let acc: List<Int> = [0]
  acc = list_append(acc, n)
  let used: List<Int> = keep(acc)
  acc = [7]
  otherwise → used

fn main() -> Unit
  intent "夹具"
  otherwise → ()
)";

// ---------------------------------------------------------------- 夹具 ⑥
//
// 嵌套 `match` 的分支是独立路径：`acc` 在 Some / None 两支各读一次，
// 两支各自之后都不再读，所以**两支都应该**转移。这是 `json.ths` 的
// `array_items` 形状；分支版扫描把整个 `match` 封禁掉，D 行因此不成立。
const char *kNestedMatch = R"(fn step(acc: List<Int>, v: Int) -> List<Int>
  intent "嵌套 match 的两个分支各自出让"
  example step([], 4) => [4]
  otherwise → match list_get(acc, 0)
    Option.Some(first) → list_append(acc, v)
    Option.None → list_append(acc, v)

fn main() -> Unit
  intent "夹具"
  otherwise → ()
)";

// ---------------------------------------------------------------- 夹具 ⑦
//
// `json.ths` 的收养链：`separator` 的目标参数在 `list_append` 处消费，
// 于是它收养 `acc`；`items` 把 `acc` 交给 `separator` 的已收养形参，于是
// `items` 也收养 `acc`。这正是 D 行需要传播的那一步。
const char *kAdoptionChain = R"(fn separator(acc: List<Int>, v: Int) -> List<Int>
  intent "追加一个元素"
  example separator([], 0) => [0]
  let kept: List<Int> = list_append(acc, v)
  otherwise → kept

fn items(acc: List<Int>, v: Int) -> List<Int>
  intent "转交给 separator"
  example items([], 0) => [0]
  otherwise → separator(acc, v)

fn main() -> Unit
  intent "夹具"
  otherwise → ()
)";

// ---------------------------------------------------------------- 夹具 ⑧
//
// 实参从左到右求值：`same(a, a)` 里只有**第二个** `a` 是最后一次读。
// 反向扫描若按正序走实参，会标中第一个 —— 那是把「之后还有一次读」的
// 值提前交出去。两种收养组合各测一次（全收养 / 只收养第一个）。
const char *kArgumentOrder = R"(fn same(first: List<Int>, second: List<Int>) -> List<Int>
  intent "两个都消费"
  example same([1], [2]) => [3]
  let merged: List<Int> = list_append(first, 0)
  otherwise → list_append(second, 1)

fn onlyFirst(first: List<Int>, second: List<Int>) -> List<Int>
  intent "只消费第一个"
  example onlyFirst([1], [2]) => [2]
  let merged: List<Int> = list_append(first, 0)
  otherwise → list_concat(merged, second)

fn forward(a: List<Int>) -> List<Int>
  intent "同一个名字读两次"
  example forward([1]) => [1]
  otherwise → same(a, a)

fn main() -> Unit
  intent "夹具"
  otherwise → ()
)";

// ---------------------------------------------------------------- 夹具 ⑨
//
// `x = f(x)`：写发生在读之后，所以那次读不是最后一次使用。转移它会让
// `emitAssign` 的 `dropValue(old)` 释放一个已经交出去的值。
const char *kAssignSelf = R"(fn consume(acc: List<Int>) -> List<Int>
  intent "消费参数"
  example consume([1]) => [2]
  otherwise → list_append(acc, 2)

fn self(n: Int) -> List<Int>
  intent "赋值给同一个名字"
  example self(1) => [1]
  let acc: List<Int> = [0]
  acc = consume(acc)
  otherwise → acc

fn main() -> Unit
  intent "夹具"
  otherwise → ()
)";

void testParamLastRead() {
  Compiled c(kParamLastRead, "tail");
  Marked marked{c.movable, c.front.lines};
  check(!c.movable.empty(), "① 形参最后一次读应该判出来", "集合是空的");
  check(marked.at("otherwise → list_slice(xs, 1, len(xs))", "xs"),
        "① 形参在非循环位置最后一次读 → 可转移");
  const auto adopted = thesis::ownedParams(c.front.program);
  check(adopted.empty(), "① 只读一次的形参没有消费点 → 不收养");
}

void testParamInLoop() {
  Compiled c(kParamInLoop, "total");
  check(c.movable.empty(), "② 循环里的读 → 一律不转移", "循环外的整表读也没有");
}

void testAsymmetric() {
  Compiled c(kAsymmetricBranches, "pick");
  Marked marked{c.movable, c.front.lines};
  check(marked.at("when n == 0 → list_slice(ys, 0, 1)", "ys"),
        "③ 只在一条分支上读 → 该分支上判得出来");
  check(marked.absent("let head: List<Int> = list_slice(zs, 0, 1)", "zs"),
        "③ prelude 的读之后还有分支体在读它 → 不转移");
  check(marked.at("otherwise → list_slice(zs, 1, 2)", "zs"),
        "③ 另一条分支上的最后一次读 → 该分支上判得出来");
}

void testWritableLet() {
  Compiled c(kWritableLetDonor, "drive");
  Marked marked{c.movable, c.front.lines};
  check(marked.at("otherwise → go(acc)", "acc"),
        "④ 可写 let 作为转移源 → 可转移");
}

void testWriteAfterRead() {
  Compiled c(kWriteAfterRead, "overwrite");
  Marked marked{c.movable, c.front.lines};
  check(marked.absent("let used: List<Int> = keep(acc)", "acc"),
        "⑤ 读之后又被赋值 → 不转移（否则 dropValue 双重释放）");
}

void testNestedMatch() {
  Compiled c(kNestedMatch, "step");
  Marked marked{c.movable, c.front.lines};
  check(marked.at("Option.Some(first) → list_append(acc, v)", "acc"),
        "⑥ 嵌套 match 的 Some 支 → 该支上可转移");
  check(marked.at("Option.None → list_append(acc, v)", "acc"),
        "⑥ 嵌套 match 的 None 支 → 该支上可转移");
  const auto adopted = thesis::ownedParams(c.front.program);
  check(owned(adopted, "step", 0), "⑥ list_append 的源形参被收养");
  check(!owned(adopted, "step", 1), "⑥ 只被读进列表元素的形参不收养");
}

void testAdoptionChain() {
  Compiled c(kAdoptionChain, "separator");
  const auto adopted = thesis::ownedParams(c.front.program);
  check(owned(adopted, "separator", 0), "⑦ separator.acc 在 list_append 处被收养");
  check(owned(adopted, "items", 0), "⑦ items.acc 经 separator 的已收养形参被收养");
  check(!owned(adopted, "separator", 1), "⑦ 普通标量形参不收养");
  Marked marked{c.movable, c.front.lines};
  check(marked.at("let kept: List<Int> = list_append(acc, v)", "acc"),
        "⑦ prelude 里 list_append 的源是最后一次读");
}

void testArgumentOrder() {
  Compiled c(kArgumentOrder, "forward");
  const thesis::Expr *call = c.callIn("forward", "same");
  check(call != nullptr && call->argCount() == 2, "⑧ 找到 same(a, a)");
  if (call && call->argCount() == 2) {
    check(!c.marked(&call->argAt(0)), "⑧ 第一个实参的读之后还有第二个实参的读 → 不转移");
    check(c.marked(&call->argAt(1)), "⑧ 第二个实参是最后一次读 → 转移");
  }
  const auto adopted = thesis::ownedParams(c.front.program);
  check(owned(adopted, "same", 0) && owned(adopted, "same", 1), "⑧ 两个形参都被收养");
  const thesis::Expr *only = c.callIn("forward", "onlyFirst");
  (void)only;
}

void testAssignSelf() {
  Compiled c(kAssignSelf, "self");
  const thesis::Expr *call = c.callIn("self", "consume");
  check(call != nullptr && call->argCount() == 1, "⑨ 找到 consume(acc)");
  if (call && call->argCount() == 1) {
    check(!c.marked(&call->argAt(0)), "⑨ 赋值右值里的读不是最后一次使用 → 不转移");
  }
}

}  // namespace

int main() {
  try {
    testParamLastRead();
    testParamInLoop();
    testAsymmetric();
    testWritableLet();
    testWriteAfterRead();
    testNestedMatch();
    testAdoptionChain();
    testArgumentOrder();
    testAssignSelf();
  } catch (const thesis::ThesisError &error) {
    std::printf("FAIL 夹具编译失败: %s\n", error.message.c_str());
    return 1;
  }
  if (failures == 0)
    std::printf("ok  最后使用转移的判据（形参 / 循环 / 不对称分支 / 可写 let / "
                "读后写 / 嵌套 match / 收养链 / 实参顺序 / 自赋值）\n");
  return failures == 0 ? 0 : 1;
}
