# 最后使用转移：设计稿（ROADMAP 2.10）

状态：**已实现（2026-11-19，提交 `86b5b0c`）**。设计稿先于实现合入，照 2.1 §7.1 的先例；
验收见 [PHASE-2.10.md](verifications/PHASE-2.10.md)。前置：[values 值语义](ROADMAP.md) §2、
[memory-design.md](memory-design.md)、[capability-design.md](capability-design.md)（形参不可写的先例）。

## 0. 要解决的问题（实测）

`examples/json.ths` 解析大输入慢。根因不在 JSON 解析器里，在语言层。

真正的代码长这样（`examples/json.ths:388`）：

```thesis-sketch
fn array_separator(src: Bytes, at: Int, depth: Int, value: Json, acc: List<Json>) -> Result<Step, JsonError>
  let kept: List<Json> = list_append(acc, value)
  when byte_at(src, at) == 44 → array_items(src, skip_space(src, at + 1), depth, kept)
  ...
```

`acc` 是**形参**。值语义下形参是共享的（调用方还持有它），所以 `thesis_list_append_take`
拿到的是一个计数 ≥ 2 的列表，`growList`（`cpp/runtime/collections.cpp:411`）**不 unique** →
每次追加都完整 `memcpy` 全表 + 逐元素重新 retain → 第 n 次追加是 O(n) → 整轮 O(n²)。

**一个先要记住的事实（本轮实测）：形参根本不能赋值。** 写 `acc = list_append(acc, i)` 会报
`不能给 acc 赋值：它是形参或者闭包捕获的值`。这是 1.8「只有声明它的 `let` 能改」的直接后果，
也是本设计稿 §2 规则二的前提——形参的值从声明到返回恒定，所以「最后一次读」是一个与路径无关的静态事实。

现有的两处所有权转移都够不到它：

| 机制 | 位置 | 只对谁生效 |
|---|---|---|
| `assignmentTransfer_` | `emit_functions.cpp:7-30` | `x = list_append(x, …)` 的**绑定槽**（有 alloca 的 `let`） |
| 同上的 Text 版本 | `emit_functions.cpp` 左脊柱 | `s = s + x` 的本地绑定 |
| `takeUpdateSource` | `emit_collections.cpp:43` | 转调上面两者；其余情况退化成 `take()` |

形参被绑成 `scope_[name] = &*argument`（`emit_functions.cpp:164`），**没有 alloca、不在
`ownedSlots_` 里**，于是每一处引用都是 `Ownership::Borrowed` → `take()` 走 `copyValue()` → retain。
`acc` 在每一层递归里都 retain 一次，列表永远不 unique。

**这不是缺陷，是值语义的直接后果。** 修不了运行期——运行期无从知道「这个绑定之后还会不会被读」。
只有编译器知道。所以这是 2.10 的全部内容。

> **关于数字的诚实话。** ROADMAP 2.6 记的「5.28 MB 16.9 秒」在本机无法复现成一个可比的解析耗时：
> `thesis run` 每次都把 590 行的 `json.ths` 重新编一遍（实测编译约 2.6 秒），把解析时间完全淡化了；
> `thesis build` 又要求一个 `thesis.toml` 项目（依赖 2.8）。本轮实测可以确定的是两件事：
> ① 解析耗时随元素数超线性增长（8000 元素约 1.15 秒、16000 约 2.68 秒，含编译基线）；
> ② 输入到约 **32000 个元素就裸崩溃（exit 253）**，见下。
> 所以 2.10 的验收不能拿绝对秒数当唯一门，必须先把 2.11 修了、再用构建产物计时。

### 0.1 本轮实测撞到的新阻塞：互递归逃掉了探栈

大于约 32000 个元素的数组输入让 `json.ths` **裸崩溃**：退出码 **253**，stderr 一个字也没有。

253 = `0xC00000FD & 0xFF`，也就是 Windows 的 **`STATUS_STACK_OVERFLOW`**——
进程吃掉了整个栈，没走到任何 QPA 处理。

**为什么 1.12 的栈探针没接住它。** 1.12 的约定是「栈溢出 → `thesis: 栈溢出` → 退出码 70」。
但探栈**只在直接递归的调用点发**（`emit_calls.cpp:398` 的注释写明：每函数都探会改变所有函数的 IR 形状）。
`json.ths` 的解析器是**互递归**：`parse_array` → `array_items` → `array_separator` → `array_items`……
每个元素两层帧，而这两个函数都**不是直接递归**，于是探针一个也没插，栈溢出不被捕获。

这是 1.12 的一个真实缺口，也是 2.10 的先决条件：在它修好之前，5.28 MB 的验收程序
根本跑不到解析结束，而会先死在栈上。所以它单独立为 **2.11**，排在 2.10 前面。

## 1. 形状

**一个绑定在它的最后一个使用位置，把所有权移出去，即使它是形参或闭包捕获。**

不新增关键字，不新增类型，不要求用户标注。用户写的代码一个字节不变——变的是发射出的
retain 次数。

拿 `json.ths` 的真实形状说（它已经是这个形状，不需要改）：

```thesis-sketch
fn array_separator(src: Bytes, at: Int, depth: Int, value: Json, acc: List<Json>) -> Result<Step, JsonError>
  intent "元素之后：逗号继续，闭方括号收尾。"
  example array_separator(text_bytes("]"), 0, 0, Json.Null, []) => Ok(Step.At(Json.Array([Json.Null]), 1))
  let kept: List<Json> = list_append(acc, value)   # ← acc 的唯一一次读，就在这里
  when byte_at(src, at) == 44 → array_items(src, skip_space(src, at + 1), depth, kept)
  when byte_at(src, at) == 93 → Ok(Step.At(Json.Array(kept), at + 1))
  ...
```

`acc` 在 `list_append(acc, value)` 里被读，此后整个函数体里再没有第二处读它。
所以这一次读就是它的最后一次读 → 所有权移进 `list_append` → 不 retain → `refs == 1`。

**但是这条链上不止一处 retain。** 本轮用真 runtime 量过（`cpp/tests/probes/last_use/lu_chain.cpp`，精确复刻
`array_items ↔ array_separator` 的三帧形状，`thesis_collection_copy_count()` 计数）：

| 改法 | 追加时 `refs` | 语义拷贝 | 每追加均摊 |
|---|---|---|---|
| A 现状（`take()` 认领 + `emitArgument` 认领） | 3 | 99/399/1599/6399 | **1.00** |
| B **只改 `take()`** | 2 | 99/399/1599/6399 | **1.00**（零收益） |
| C **只改 `emitArgument`** | 2 | 99/399/1599/6399 | **1.00**（零收益） |
| D 两处都转移 | **1** | **0** | **0.00** |

**只改一处等于没改。** `refs == 2` 仍然不 unique，`growList` 照样整表 memcpy。
所以 §5 原稿那句「`take()` 是所有转移的唯一出口」是**错的**：两个 retain 出口（`take()`
与 `emitArgument`）必须同时关掉，再加一个抑制（出让方槽的释放），共三件（§5.1）。

两处认领在 IR 里的位置（`j2.ll`，`array_separator` 帧）：

1. `take(acc)` 在 `list_append(acc, value)` 处 → `copy.value` + `retain_5`（`j2.ll:3502-3503`）。
2. `emitArgument(kept)` 在递归调用处 → `copy.value4` + `retain_5`（`j2.ll:3523-3524`），
   因为 `kept` 是**可写 `let`**（`scope_.count("kept") == 0` → `stable == false`）。

**第 2 条正是规则二要排除的那一类。** 这条链要 refs=1，两处都得转移，而其中一处是
可写 `let`。规则二按原样写，2.10 对 `json.ths` 的收益是**零**。§2 规则二因此重写。

**这个例子同时说明了为什么规则三（循环内不转移）不碍事**：问题不在循环里，而在一次普通的
函数调用参数位置。`json.ths` 的「循环」其实是递归——每一层递归是一个**独立的函数调用**，
各自的 `acc` 是一次性的。这对 last-use 是最理想的形状。

## 2. 规则

**规则一：转移的判据是「此后不再读」。** 一个绑定 `x` 的一次**读**（`Ident` 出现在值位置）
可以转移，当且仅当在这次读之后、沿着所有控制流路径，`x` 都不再被读。之后写它不算读
（写会覆盖，不需要旧值）——**但规则二对可写绑定加了一条：此后也不得再写**，理由见下。

**规则二（已重写：原稿把 `json.ths` 最关键的一处排除在外）。**

原稿写的是「只有不在 `writable_` 里的名字才考虑转移，可写绑定交给 `assignmentTransfer_`」。
**这条被实测推翻**：`json.ths` 要 refs=1，必须转移 `kept`，而 `kept` 是可写 `let`
（§1 的表：只改 `take()` 是零收益）。而 `assignmentTransfer_` 只管
`x = list_append(x, …)` / `s = s + x` 这两种**赋值**形状（`emit_functions.cpp:7-30`），
`let kept = …; array_items(…, kept)` 不是赋值，它够不到。

重写后的规则二：

- **转移的适用对象是「一个绑定的最后一次读」，与它可不可写无关。** 形参、闭包捕获、
  `const`、可写 `let` 一视同仁。判据只有规则一（此后不再读）。
- **可写绑定多一个义务：转移之后，该绑定的槽必须被标记为「已移出」。** 抑制它
  作用域退出时的 `release`（`cleanupRoots`）以及下一次赋值的 `dropValue(old)`。
  这是安全性的必要条件，不是优化：槽里那一份所有权已经交给被调方了，再释放一次就是
  双重释放。实测见 §5.1。
- **`assignmentTransfer_` 保持原样、优先级更高。** 当一次读同时落进它的判据
  （`emit_collections.cpp:44` / `emit_expr.cpp:156` 的 `transferSlot`），走老路，
  last-use 不插手——否则同一份所有权被移走两次。两者重叠时老路赢。
- **写之后不能再转移。** 规则一说「之后写它不算读」，但**转移发生在写之前、写之后再转移
  同一槽的旧值就是悬垂**。所以判据是「此后既不读也不写」，即真正意义上的最后一次使用。
  这一条只在可写绑定上有意义（不可写绑定不会被写）。

**为什么原稿的顾虑不成立。** 原稿说「可写绑定的值随时可能被覆盖，last-use 就得考虑写之后
又读」。上面最后一条已经把它挡住了：此后有写就不转移。代价是少优化，不是不安全。

**规则三：循环体内的读，永不转移。**
`for` / `while` 的循环体里的任何读都不算最后一次——因为循环体要执行多次，
每次转移就等于把同一个所有权移走多次，第二次开始就是悬垂。
（语言按设计没有无条件 `loop`，`LANGUAGE.md:788`；只有 `while` / `for`。）

这一条是**安全性所必需的**，也是这个设计里唯一一个「保守到会漏掉优化」的地方。
但 `json.ths` 不受影响：它的累加不是循环，是递归（§1）。

**规则四：转移只对需要引用计数的类型有意义。** `Int`、`Bool`、`Float`、`Unit`、能力
（一个机器字，`null` 是真能力）没有计数，规则自动不适用，发射结果不变。

**规则五：能力不参与转移。** 能力的约束由 2.1 管（`T0461`/`T0462`），它不是可变的堆值，
转移没有意义。能力形参在 `scope_` 里但是 `Ty::Kind::Capability`，直接跳过。

## 3. 循环里的累加器怎么办（原稿这里错了，已改正）

§2 规则三让循环体内累积的**形参**得不到转移。硬要优化的自然想法是「循环里最后一次迭代」——
但那要求编译器证明「这是最后一轮」，等于解停机问题。

**原稿在这里提了一条 A 路线：「把累加器从形参改成函数内的局部 `let`，循环里靠已有的
`assignmentTransfer_` 修好」。这条路线是错的，两条理由：**

1. **形参根本不能赋值**（本轮实测）。写 `acc = list_append(acc, i)` 会报
   `不能给 acc 赋值：它是形参或者闭包捕获的值`。所以「把形参改成本地 let」不是一句机械改写，
   它改变的是函数签名和调用点。
2. **它对 `json.ths` 本来就已经是这样了**。`array_separator` 写的就是
   `let kept: List<Json> = list_append(acc, value)`——已经是局部 `let`，已经是「读形参一次」。
   而这个 `let` 拿到的仍然是 retain 过的副本，因为**问题在 `list_append(acc, …)` 里 `acc`
   那一次读**，不在结果绑在哪里。

所以正确的结论是：**`json.ths` 需要的修改是「两处认领都去掉」，用户代码零改动。**
一处是形参 `acc` 的读（`take()`），一处是可写 `let kept` 在递归实参位置的读
（`emitArgument`）。**原稿只说了前一处，而只做前一处是零收益**（§1 的表 B 行）。
`json.ths` 的累加是递归而不是循环，规则三根本不适用。

那么循环里的形参累加怎么办（例如 `while` 里把结果累进一个形参列表）？两种写法都合法，都无需 new 机制：

| 场景 | 写法 | 结果 |
|---|---|---|
| 循环 + 局部可变累加器 | 函数内 `let acc: List<Int> = []`，循环里 `acc = list_append(acc, v)` | 走已有的 `assignmentTransfer_`，O(1) 摊销，**今天就成立** |
| 递归 + 形参累加器 | `let kept = list_append(acc, v)`（`json.ths` 的形状） | 走 2.10 的 last-use，O(1) 摊销 |

两行加起来覆盖了全部清零场景，而且都是用户代码天然会写的样子。

**B 路（让编译器识别「形参在函数内被无条件重新绑定成累加结果」）不做。** 形参不可赋值，
这个模式在语言里压根不存在。写在这里是为了记录它被排除的原因。

### 3.1 还没做到的：`match` 解构出来的集合（2026-12-04 实测记录）

§3 那两行覆盖「局部 `let` 累加」与「递归形参累加」，但还有第三种形状没被覆盖：

```text
enum Box
  Box(fields: Map<Text, Int>)

fn grow(box: Box, i: Int, key: Text) -> Box
  otherwise → match box
    Box.Box(fields) → Box.Box(put(fields, key, i))
```

解构出来的 `fields` 每轮被深拷贝一次 —— 这一份拷贝就是 O(n²) 的来源。

同一形状的两种写法实测差两个数量级（16000 轮）：

| 写法 | 耗时 | 量级 |
|---|---|---|
| 局部 `let` + `map_put`（§3 第一行） | 0.10 s | O(n) |
| 枚举解构 + `map_put`（本节） | 3.10 s | O(n²) |

**根因不在 `donorRoot`，在解构本身。** `emitMatch` 给每个绑定做
`registerOwnedSlot` + `storeOwned(…, Ownership::Borrowed, …)`，而 `storeOwned`
对 `Borrowed` 走的是 `take()` → `copyValue()`，也就是**每一轮深拷贝整张 map**。
不管分支里是就地更新还是转手调用，代价都一样（都测过）。

**为什么现在不修。** 要修就得让 `match` 的主体会员在「最后一次使用」时移交，
也就是把 last-use 的分析面从「`Ident` 读」扩到「`match` 主体的读」。这会动到：

* `last_use.cpp` 的 `Scanner::match`（分支汇合点）；
* `emit_expr.cpp` 的 `emitMatch`（主体与绑定的所有权登记）；
* `donorRoot` 的查询顺序（`slots_` 里那是借来的槽，`ownedSlots_` 永远查不到）。

三处都在所有权系统的核心，而判错的后果是双重释放或悬空 —— 这不是「跑一遍测试
看看」能收敛的改动。记在这里，等有真实用户在这条形状上撞到再说，而不是现在猜。

**规避办法（今天就能用）**：把集合放在**可写 `let`** 里直接更新，别过枚举解构。
那走 §3 第一行，O(1) 摊销。

## 4. 为什么不做别的写法

**为什么不是借用检查器（borrow checker）。** Rust 的借用分析是为了在没有 GC 的前提下证明
「读和写不重叠」。thesis 有引用计数，永远不会有悬垂——last-use 在这里**不是正确性机制，
是性能机制**。用一个为了正确性设计的重量级分析去换常数因子，是拿原则 1.1（读一遍能懂）
换微秒。

**为什么不是「所有形参都默认转移」。** 那会让调用方的值在调用后失效，与值语义直接冲突
（值语义的前提是「传参是复制」）。而且调用方还持有时怎么算？必须有「此后不再读」这个判据，
而这个判据只有 last-use 给得出。

**为什么不要求用户标注（`move x`）。** 这是「同一件事的第二种写法」——原则 01。用户不该
为了性能去写一个语义不同的关键字。真需要显式控制的那天，答案也不是 `move`，是让默认行为
足够好。

## 5. 实现形状（给实现看的部分）

**先纠正一句原稿结论：「`take()` 是所有转移的唯一出口」是错的。** 实测表明存在三个
互相独立的认领点，且必须全部拿下（只拿前两个是零收益，只拿前两个而不抑制槽释放是 UAF）。

### 5.1 三个认领点（实测钉死的，不是推导）

| # | 位置 | 代码 | `json.ths` 里的 IR |
|---|---|---|---|
| 1 | 被调方形参的读 | `take()`（`emit_ownership.cpp:108-118`）`Borrowed → copyValue` | `j2.ll:3502-3503` `copy.value` + `retain_5` |
| 2 | 调用方实参位置的读 | `emitArgument()`（`:53-58`）`Borrowed && !stable && needsRc → trackOwned(copyValue(…))` | `j2.ll:3523-3524` `copy.value4` + `retain_5` |
| 3 | 出让方槽的作用域退出释放 | `cleanupRoots()`（`:135-150`）与 `emitAssign` 的 `dropValue(old)`（`emit_functions.cpp:37`） | `j2.ll:3618-3619` `release_8(%kept); store null → %kept` |

只做 1+2 → `refs == 1`，`growList` 走 unique 快路。**但 3 必须同时做**，否则：

- **unique-fit 分支（`out == 调用方指针`）** → 调用方槽仍认为自己是所有者，退出时
  `release` 一次 → 读已释放内存 → **ASan heap-use-after-free**
  （`cpp/tests/probes/last_use/lu_sound3.cpp` 分支 1，`0x508000000028`）。
- **unique-grow 分支（`out != 调用方指针`）** → `growList` 内 `thesis_release(owned)`
  （`collections.cpp:404-470`）已经放掉调用方的唯一一份，槽变成悬垂 → 帧退出发
  `release` → **ASan heap-use-after-free**（`lu_sound3.cpp` 分支 2，`0x503000000078`）。
- **只改 1、不改 2，且调用方保持「认领 + 调用后释放」** → `refs == 2` 不变，收益为零；
  如果反过来只改 2、保留调用方的释放 → 同样 UAF（`cpp/tests/probes/last_use/lu_sound4.cpp`）。
- **1+2 都做、但不标记槽已移出** → 增长路径 `out != slot`，帧退出释放旧槽 →
  **ASan heap-use-after-free @`0x5030000000a8`**（`cpp/tests/probes/last_use/lu_chain2.cpp` 场景 2）。

⇒ **转移是一个三元组：`(调用方实参, 被调方形参, 出让方槽)`。三者必须在同一帧内同时切换，
少一个就是无效或 UAF。** 这条是 2.10 的实现契约，写进验收且用 ASan 跑。

### 5.2 具体改法

- **不改 AST。** 判据在发射前由一趟线性扫描得出，结果写进一个 `std::set<const Expr *>`
  （「这些 `Ident` 节点可以转移」），挂在 `Emitter` 上，`emitIdentValue` / `emitArgument` /
  `take()` 路径查它。
- **扫描范围是一个函数体**（`emitFunctions` 的 `fn.body`）。需要的东西现在都有：
  - 哪些名字是形参 → `typed_.fnParams.at(declaration)`（`emit_functions.cpp:165` 已经在用）
  - 哪些名字可写 → `writable_`（**注意：形参不进 `writable_`**，`emit_functions.cpp:164-165`
    只填 `scope_` / `slotTy_`；可写 `let` 在第 41/171 行插入）
  - 闭包捕获的名字 → 用现成的捕获集合
  - 循环体边界 → 遍历到 `ExprKind::For` / `While` 时，把子树里所有 `Ident` 标记为「不可转移」
- **判定**：对函数体做一次**反向**线性遍历（从最后一个语句往前），维护「这个函数里已经
  见过的读名字」。每个名字**反向遇到的第一个读**就是它的最后一次读。
  分支的处理（已修正原稿的过保守）：`when` / `match` 的**每条路径分别判**，不要求「所有
  支共享同一个最后使用点」。`json.ths` 的 `kept` 在 44 支（`j2.ll:3522`）与 93 支
  （`j2.ll:3555`）各读一次，两条路径各自之后都不再读，**两条都可以转移**。
  唯一要保守的是**汇合点之后**：如果一条路径转移了、另一条没转移，汇合之后不能再读该名字
  （或者干脆不在这种形状上转移）。
- **发射**：
  1. `take()` 加 `bool mayMove`（或让 `EmitValue` 带 `Movable` 标记），为真时跳过 `copyValue`。
  2. `emitArgument` 在“实参是最后一次读 且绑定拥有槽”时跳 `trackOwned(copyValue(…))`，
     并把该槽的 root `active` 置 `false`（`roots_.at(ownedSlots_.at(slot)).active`）。
  3. `emitAssign` 的 `dropValue(old)`（`emit_functions.cpp:37`）遇到已移出的槽时跳过一次。
- **不动的部分**：`assignmentTransfer_` 与 `takeUpdateSource` 保持原样，
  且 `assignmentTransfer_` 优先级更高（规则二）。

### 5.3 为什么这不是「借用检查器」

它**不证明任何东西**。所有转移决策都只影响“谁交给谁一份所有权”；即使全判错，最坏也只是回到
今天的 `refs > 1` 与整表拷贝——**慢，但不错**。真正可能错的（三重释放）被 §5.1 的三个
ASan 场景挡在实现之前。判不准就不转移，这是唯一的默认值。

## 6. 过 ROADMAP §4 的两问

**问一：它让六条原则里的哪一条变弱了？**

原则 1.1「读一遍能懂」略微变弱：两条看起来一样的 `list_append(acc, v)`，一条转移、一条不转移，
区别在于 `acc` 之后有没有被读。**这是可以接受的**，理由是它不改变任何可观察行为——
转移只影响分配次数，不影响结果，不影响错误，不影响例子。读者不需要知道它存在。

**问二：它能不能被删掉？**

能，而且代价很小。这个分析是纯粹的性能优化，删掉它只是回到今天的常数因子。
这一点必须写进实现：**任何一处判不准，答案都是「不转移」**，不是「猜一个」。

## 7. 与既有文档的关系

- **ROADMAP 2.6 的「标准④未过」**：本设计稿 §1 说清了它。2.6 的验收记录指向这里。
- **ROADMAP 2.11（新立）**：互递归没有栈探针，是 2.10 验收程序的**前置条件**。
  在 2.11 修好之前，5.28 MB 的数组输入会先死在栈上（exit 253），跑不到解析结束。
- **ROADMAP §2.3（内存模型）**：last-use 不改变计数语义，只是少一次 retain/release。
  多线程落地（6.1）时它继续成立，因为「共享对象永不原地修改」的前提是 `refs < 0`，
  而 last-use 转移的是 `refs == 1` 的本地独占值。
- **`LANGUAGE.md`**：last-use **不进规格**。它不是语义，是实现细节，规格里不写。
  这一条要写进 5.1 的规格冻结范围。

## 8. 验收

0. **先过 2.11（已完成）**：互递归探栈已能报 `thesis: 栈溢出` + exit 70（n=30000）。
   但 5.28 MB 级输入仍不可解析——那是递归深度问题，不是探针问题。
1. **基准必须用构建产物，不能用 `thesis run`**。本轮实测：`thesis run` 每次都把 590 行的
   `json.ths` 重新编一遍（编译约 2.6 秒），完全淡化了解析时间（15000 元素时全量与不解析
   的差距只有约 0.06 秒，在噪声里）。可行的办法两个：用 `thesis build` 产出二进制后计时
   （需要 `thesis.toml`，依赖 2.8），或者在 C++ 测试里直接用
   `thesis_collection_reset_copy_stats()` / `thesis_collection_copy_count()`
   （`cpp/runtime/collections.cpp:368,99`）断言**追加拷贝次数**——这比秒数稳定，也更直接：
   bug 的定义就是「每次都拷」，不是「慢 142 倍」。
2. 形参在非循环位置最后一次读时，追加拷贝次数从 O(n) 降到 0——**这是主验收**。
   具体数字已由本轮的 `cpp/tests/probes/last_use/lu_chain.cpp` 钉死，实现后必须复现这个表：

   | 改法 | 进入 `append` 时 `refs` | 追加 n 次的语义拷贝次数 | 每追加均摊 |
   |---|---|---|---|
   | A 现状 | 3 | 99 / 399 / 1599 / 6399（n=100..6400） | **1.00** |
   | B 只改 `take()` | 2 | 同上 | **1.00**（零收益） |
   | C 只改 `emitArgument` | 2 | 同上 | **1.00**（零收益） |
   | D 两处都转移 | **1** | **0** | **0.00** |

   **B 与 C 两行是反证，必须一起测**：只改一处完全无效，`refs == 2` 就不是 unique。
   只跑 D 行会掩盖「实现只做了一半」的回归。
3. **三个 ASan 场景逐条过**（§5.1）：
   - `out == 调用方指针`（unique-fit）时，帧退出**不**释放已转移的槽；
   - `out != 调用方指针`（unique-grow）时，`growList` 已放掉旧缓冲，帧退出也**不**再释放；
   - 已移出槽之后**又被赋值**时，`dropValue(old)` 不再执行。
   三个场景分别对应用 `cpp/tests/probes/last_use/lu_sound3.cpp`（分支 1/2）与 `lu_chain2.cpp`（场景 2），
   它们的“反向配置”（不标记移出）均已在 ASan 下实测报 heap-use-after-free，
   不能只在正面验证。
4. `examples/` 全部 416+ 例子逐例 leak 通过——转移不能漏掉一次释放。
5. 一个专门的夹具：形参在非循环位置最后一次读、在循环里读、在分支两侧不对称地读、
   可写 `let` 作为转移源、可写 `let` 转移后又被赋值，五种情况各断言发生/不发生。
6. `ctest` 全绿（含 ASan）。
7. 现有代码的 emit 原始字节**允许改变**（这是本包与 1.x 各包不同的地方——它就是要改
   retain 序列），但 `thesis test` 的全部输出字节必须不变。

## 9. 剩下的问题

**① 秒数门槛的依赖链。** 「< 0.5 秒」这个数字依赖一个能计时的构建产物，而构建依赖 2.8。
所以 2.10 与 2.8 的先后关系是：**拷贝次数验收不依赖 2.8**（可以现在做），
**秒数验收依赖 2.8**（放到 2.8 之后补）。不要把两者绑在一起。

**② 递归深度（2.11 已实现，本条部分兑现）。** 2.11 已用调用图 SCC 修好了探针（实测：
n=8000 → exit 0 `parsed ok`；n=30000 → exit 70 + `thesis: 栈溢出  位置 jq.ths:143，
函数 parse_value`，原为裸崩 253）。但探针只能把裸崩变成合规陷阱，
**不会让它能解析 5.28 MB 的数组**——递归下降一元素两层帧这个事实没变。
所以开放问题仍然在：要么解析器改成显式栈（循环 + 自己的栈），要么提高栈预算。
这不阻碍 2.10 的拷贝次数验收（主验收用 `lu_chain` 形状的夹具，不依赖大输入），
但阻碍「5.28 MB 秒数验收」。写在这里是为了不让它变成实现之后才发现的意外。
