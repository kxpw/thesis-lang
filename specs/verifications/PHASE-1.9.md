# 工作包 1.9：API 去哨兵、删组合子

状态：**完成（2026-11-13）**。实现基线 `78102af`（集合值语义，1.8）。

## 语义

标准库里不再有任何带 `fallback` 形参的函数。可能缺值的读取一律返回 `Option`，越界、键不存在、解析失败、变量未设置都是 `None`，不是陷阱：

| 旧写法 | 新写法 |
|---|---|
| `list_get(xs, i, fallback)` | `list_get(xs, i) -> Option<T>` |
| `map_get(m, k, fallback)` | `map_get(m, k) -> Option<V>` |
| `text_to_int(s, fallback)` | `text_to_int(s) -> Option<Int>` |
| `env_get(name, fallback)` | `env_get(name) -> Option<Text>` |

- `list_get`：负索引、越界、空列表给 `None`，命中给 `Some(元素)`。
- `map_get`：键不存在给 `None`，命中给 `Some(值)`；`map_has` 不变。
- `text_to_int`：严格十进制解析，前导/尾随空格、`0x10`、空串、单独 `+`/`-`、超 64 位范围都给 `None`，成功给 `Some(n)`。底层 ABI 改为 `thesis_text_parse_int(text, &out)`（成功返回 1 并写 `out`，失败返回 0），由发射器包成 `Option<Int>`；解析逻辑抽到 `runtime/int_parse.h`，常量求值与运行时共用同一套严格规则。
- `env_get`：变量已设置给 `Some(值)`（**空串也是 Some("")**），未设置给 `None`。Windows 下用 `GetEnvironmentVariableA` 区分「空值」与「不存在」。把环境访问收进 `Env` 能力是 2.1，本包只去哨兵。
- `text_slice` 仍返回 `Text`（越界夹紧，总产出文本），不改 `Option`——可能缺值的读取才返回 `Option`。

`iter` / `next` / `map` / `filter` / `fold` / `collect` 六个组合子内建与 `Iterator<T>` 类型删除，遍历用 `for`。词法不再把这些名字当特殊名字，用户可以定义同名函数（`fn next<T>(x: T) -> T` 等照常编译）。`Iterator` 作为类型名出现时报 `T0403`「Iterator 已删除」，提示「1.9 删除了迭代器和组合子；遍历用 for」；用户自定义的同名枚举仍按普通枚举解析。

旧的三参数写法报 `T0413`「<函数> 参数数量错误」，提示写明新写法（如「新写法：list_get(xs, i) 返回 Option<T>，越界是 None，用 match 处理」）。

配套修复：`let` / `const` 的右值是 `match` 时，语法层不再多要一个 `NEWLINE`（`match` 的缩进块已把行尾和 DEDENT 吃掉，与分支体同例，`parser.cpp`）。这让「把 `match` 结果绑到名字」成为去哨兵后的标准写法。

## 验收清单（对应 ROADMAP-DETAIL §1.9 测试标准）

- [x] ① 源码里搜不到 `fallback` 形参：`cpp/src` 与 `cpp/runtime` 中仅剩 `runtime/memory.h` 一条无关注释（讲类型注册表设计），标准库 API 无 fallback 参数。
- [x] ② 每个改签名的函数都有「有值 / 没有值」example：`ok-list-get-option`、`ok-map-get-option`、`ok-text-to-int-option`、`ok-env-get-option` 四个正夹具共 20 条 example 全过，覆盖 Some 与 None 两支。
- [x] ③ 旧三参数写法报参数个数错误且提示写明新写法：四个 `err-*-fallback` 夹具在 human / short / json 三种渲染下均断言「参数数量错误」，json/short 含 `T0413`，human/json 含新写法提示。
- [x] ④ `iterator` 测试目标（1.8 后 42 条）与 `examples/iterators.ths` 删除；`phase3` 用到组合子的用例改写或删除（117 → 112）；数量写进提交说明。
- [x] ⑤ 词法里 `map`/`filter` 等不再是特殊名字：`lexer.cpp` 关键字表不含这些名字；`phase3` 含「user generic named next/collect/map/filter/fold」与「user next is an ordinary generic function」回归，全过。

## 实测结果

- **11 项 CTest 全部通过**（312.84 秒，`ctest --test-dir build --output-on-failure`）：`phase3`（112 例）、`generics`（65 例）、`modules`（69 例）、`formatter`（33 个文件语料、13935 项检查）、`collections_runtime`、`unit`（132 条）、`cli`（30 组命令行集成，含新增 `option_api_acceptance`）、`golden`（28 条诊断快照）、`typed_examples`、`memory`、`memory_jit`（17 例）。`iterator` 目标已从 CMake 移除。
- **官方例子 33 个文件、277 条断言全部通过**，逐例 `thesis test --leak-check ../examples` 为 **0 个不平衡**。
- 四个去哨兵正夹具 20 条 example 全过：`first_or_zero([7,8]) => 7` / `first_or_zero([]) => 0`、`negative_index([7]) => None`、`hit(["kept"]) => Some("kept")`；`lookup(...,"k") => Some(1)` / `lookup(...,"missing") => None`；`parse("42") => Some(42)` / `parse("abc") => None` / `parse("") => None`；`missing() => "fallback"`（None 支）/ `present() => true`（`env_get("PATH") != None`）。
- 反夹具三渲染实测：`err-list-get-fallback` short 为 `error[T0413]: list_get 参数数量错误`，json 含 `code":"T0413"` 与新写法 `hint`；`err-iterator-removed` 为 `T0403`「Iterator 已删除」+「遍历用 for」。`err-example-constant-list-read`（期望值里写 `list_get([1],0)`）报 `T0456`，顶替被删的迭代器常量夹具，保持 `err-example-*` 计数。
- `cli` 的 `option_api_acceptance` 对五个正夹具跑 `check` + `test --leak-check`，对四个 `err-*-fallback` 在 check/test × human/json/short 下断言诊断文案与码，对 `err-iterator-removed` 断言 `T0403` 与提示。
- 编译器源码无残留迭代器 machinery：`emit_iterator.cpp`、`iterators.h` 删除，`imports.cpp`/`types_resolve.cpp` 仅保留 `Iterator` 拒绝诊断；`imports.cpp` 内建名牌表不含六个组合子。`grep` 命中的 `"next"`/`getIterator` 均为 LLVM IR 内部名字，与组合子无关。
- 单文件行数上限仍满足（最长 `parser.cpp` 976 行）；`git diff --check` 通过（仅 Windows CRLF 规范化提示）。

## 删除与迁移

- **测试目标**：`iterator`（1.8 后 42 条）整目标删除——`cpp/tests/iterators.cpp`、CMake 的 `add_executable`/`add_test` 一并移除。
- **示例**：`examples/iterators.ths`（4 条 example）删除；官方例子从 34 个文件 282 条变为 33 个文件 277 条。
- **phase3**：`cpp/tests/phase3.cpp` 从 117 例减到 **112 例**（删 5 个仅针对 Iterator 的边界用例）；其余用到组合子的义务体改写为 `for` + `list_append` 或 `let` 绑定的 `match list_get(...)`，嵌套 `match` 作为分支体保留。`examples/phase3.ths` 的 `pipeline`/`total` 改用 `for`。
- **源码**：删除 `cpp/src/thesis/emit_iterator.cpp`、`cpp/src/thesis/iterators.h`、`cpp/runtime/collections_legacy.cpp`、`cpp/docs/iterators.md`；新增 `cpp/runtime/int_parse.h`（严格整数解析，运行时与常量求值共用）。
- **夹具**：删 2 个迭代器夹具（`err-equality-iterator.ths`、`err-example-constant-iterator.ths`）；新增 11 个——5 正（`ok-list-get-option`、`ok-map-get-option`、`ok-text-to-int-option`、`ok-env-get-option`、`ok-let-match`）+ 6 反（`err-list-get-fallback`、`err-map-get-fallback`、`err-text-to-int-fallback`、`err-env-get-fallback`、`err-iterator-removed`、`err-example-constant-list-read`）。
- **改写示例**：`collections.ths`、`stdlib.ths`、`text.ths`、`records.ths`、`result_payloads.ths`、`floats.ths`、`recursive.ths`、`generics.ths`、`escape.ths`、`equality.ths`、`phase3.ths` 中的哨兵读取改为 `match`/`Option` 比较；`equality.ths` 用「未选中分支藏 `10 / 0`」证明分支选择只求值选中支，替代旧的 fallback 求值计数机器。`ok-memory-ownership.ths` 的 `memory_next_temporary` 改名 `memory_get_option`，`memory_self_assignment` 期望值随快照语义更新。
- **C++ 测试**：`unit.cpp`（新增 removed-types/removed-calls 循环与 Option 读取断言，132 条）、`modules.cpp`、`generics.cpp`、`memory.cpp`、`memory_jit.cpp`、`cli.cpp` 同步去哨兵；`generics.cpp` 的用户 `next` trait 测试保留不变（标准 ⑤）。

## 未在本包内完成

- 把环境访问收进 `Env` 能力（`env_get` 仍在宿主全局可用）属于 **2.1**；本包只把 `env_get` 改为返回 `Option<Text>`。
- 文件读写、目录遍历、`Result` 化 I/O 错误、命令行参数等标准库第二层仍待后续工作包。

## 文档

现行规则见 [collections.md](../../cpp/docs/collections.md)、[stdlib-stage2.md](../../cpp/docs/stdlib-stage2.md)、[option.md](../../cpp/docs/option.md)；`Iterator` 删除与组合子名字释放见 [generics.md](../../cpp/docs/generics.md)、[traits.md](../../cpp/docs/traits.md)。`option.md` 同步更正：Option 支持结构 `==`/`!=`（旧文档误称未实现）。