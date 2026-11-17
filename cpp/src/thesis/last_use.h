#pragma once

#include <set>

#include "thesis/ast.h"

namespace thesis {

/// 反向线性扫描：返回「可以把自己的所有权直接交给被调方」的 `Ident` 节点。
///
/// 判据见 `specs/last-use-design.md` §2：
///
///   - 这个 `Ident` 在**值位置**——不是被调用者，也不是赋值/绑定的目标；
///   - 沿它所在的这条路径往后，同名的绑定**不再被读**。写是允许的：可写绑定
///     转移之后槽会被标记「已移出」，后来的写只是覆盖一个已经空掉的槽；
///   - 这个名字没有在任何循环子树里出现过。循环的轮次不受控，一律保守排除。
///
/// 一条路径 = `prelude` 的顺序 + 一个子句体（`when` / `otherwise` 各算一条，
/// 互斥的分支各判各的，这正是 `json.ths` 的 `kept` 能被判出来的原因）。
///
/// 只有落在这个集合里的节点，发射器才可以跳过 retain、并把来源槽标记已移出。
/// 少判（该进不进）只是退回原来的拷贝语义；多判（不该进却进了）会提前释放。
/// 所以宁可少判。
std::set<const Expr *> movableReads(const FnDecl &fn);

}  // namespace thesis
