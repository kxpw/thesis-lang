# 工作包 2.4：文本

状态：**完成（2026-11-15）**。基线是 2.3 合入后的 `main`。

## 范围

ROADMAP-DETAIL §2.4 的十二个内建，加上「码点与字节的边界写明」和「拼接不再是
O(n²)」两条规则。运行期算法在 [runtime/text_ops.cpp](../../cpp/runtime/text_ops.cpp)（新），`Text`
的表示与追加在 [runtime/text.cpp](../../cpp/runtime/text.cpp)。

## 三条边界（写下来，不靠猜）

1. **下标和长度按码点算。** `text_len("你好") == 2`，不是 6 个字节。但码点也不是
   用户看到的「字」：一个 emoji 组合序列、一个带变音符号的字母在码点层是好几个。
   语言里没有「字素簇」这个概念。
2. **字节只在 `text_bytes` / `text_from_bytes` 和 `Bytes` 出现。** 那是唯一的边界。
3. **非法 UTF-8 的字节当一个 U+FFFD 码点算**（和 `utf8.cpp` 算列号的规则一致），
   所以切片、查找、大小写不会互相矛盾。`text_from_bytes` 对非法输入给
   `Result.Err(TextError.InvalidUtf8(at))`，`at` 是非法序列**起始**那个字节。

## 拼接为什么不再 O(n²)

三种写法三条路：

| 写法 | 路径 | 代价 |
|---|---|---|
| 插值 `"a{x}b"` | 每段一次 `thesis_concat` | 段数是编译期常量 |
| `a + b`（两边都可能被别人持有） | `thesis_concat` 另分配一份 | 一次拷贝，正确 |
| `s = s + x`（赋值回同一个名字） | `thesis_text_append_take` | **摊销 O(1)**，容量按几何级数长 |

关键在第三条：发射器在 `emitAssign` 里认出了「左脊柱的叶子就是被赋名的那个本地
绑定」，于是把槽的所有权**移交**给追加调用（`assignmentTransfer_`，和 1.8 的集合
更新是同一套机制）。运行期只有一个判据：**引用计数是不是 1**。是就地追加，不是
就另分配并释放旧的。有人共享时绝不就地改——那等于改了别人的值。

为此新增了第六个内建堆类型 `THESIS_HEAP_TEXTBUF`（载荷 `[i64 长度][i64 容量][字节][NUL]`）。
`Text`（type 1）保持原样：字面量在只读段，容量等于长度，永远走「另分配」那一支。
`thesis_text_data` / `textSize` 是唯一两处按类型分叉的地方。

## 修复的真实缺陷

实现过程中撞到的、值得记下来的两件事：

1. **`Bytes` 的临时值从来不释放。** `needsRc(Ty::Bytes)` 是 true，但
   `Emitter::valueVisitFor` 的分支只写了 `Text | Path | List | Collection` ——
   2.3 加 `Bytes` 时漏了这一支。2.3 里 `fs_read_bytes` 的返回值只在 `match` 里用，
   匹配出来的负载由 `match` 自己释放，所以看起来没漏；2.4 的 `text_bytes` 让 `Bytes`
   直接出现在表达式里（`text_bytes(s) == text_bytes(s)`），内存基线检查立刻抓到
   「每调用一次多 1 个对象」。**这是 2.3 的缺陷，由 2.4 暴露。**

2. **`thesis_concat` 在第一个 NUL 处截断。** 它原来写的是
   `std::string(thesis_text_data(a)) + thesis_text_data(b)`，而 `std::string(const char*)`
   数的是 `strlen`。这和 ROADMAP §10 第 1 条（「`Text` 是带长度的合法 UTF-8」、
   可含 NUL）直接矛盾 —— 2.3 已经把读路径改到字节长度上，唯独拼接这条漏了。
   改成按长度 `append`。`tests/text_runtime.cpp` 的 `testConcatKeepsNul` 钉住它。

## 验收清单（对应 ROADMAP-DETAIL §2.4 测试标准）

| 标准 | 结果 |
|---|---|
| ① 每个函数至少五条 example，含空文本、非 ASCII、分隔符在开头和结尾 | ✅ [examples/text_ops.ths](../../examples/text_ops.ths) 共 **73 条 example**，13 个函数，每个 5 条以上 |
| ② 往返性质各一条：`text_join(text_split(s, sep), sep) == s`；`text_from_bytes(text_bytes(s)) == Ok(s)` | ✅ `join_round_trip` / `bytes_round_trip`（examples，含空串、`",a,"`、`"a,,b"`、中文）；`tests/text_runtime.cpp` 的 `testSplitJoinRoundTrip` / `testBytes` 再钉一遍，含 NUL |
| ③ 循环里拼接 10 万次是线性时间 | ✅ `testAppendIsAmortized`：10 万次追加**新增分配次数 < 64**（逐份拷贝会是 10 万次），容量落在 `[10 万, 40 万)`，且容量够时**指针不动**（就地追加）。用分配次数而不是计时器——CI 上计时不可信 |
| ④ 用三种自然语言的文本各跑一遍大小写与查找 | ✅ `testCase` / `testFind`：英语、法语（Latin-1）、希腊语、俄语（西里尔）各一组；`shout` / `whisper` 的 example 也覆盖 |
| （设计自加）非法 UTF-8 的回报 | ✅ `testBytes`：非法续字节、过度长编码、代理对、`> U+10FFFF`、截断序列，各断言 `at` |

## 实测结果

- `ctest`：**18/18 通过**。
- `thesis test examples`：**361 个例子通过**（2.3 是 288，2.4 新增 73）。
- `thesis check examples`：36 个文件全过（38 条「main 没有 example」警告是既有的）。
- `tests/collections_runtime` 新增 `testTextRuntime`：按步骤比较 `thesis_live_objects`
  与 `thesis_live_bytes`，每一步都必须回到基线（这条检查本身就是抓 `Bytes` 泄漏的那把尺子）。
- 单文件行数：`cpp/src/thesis` 与 `cpp/runtime` 全部 ≤1000 行。

## 未在本包内完成

- **全长大小写映射**（`ß -> SS`、土耳其语的 `i/İ`）需要 Unicode 折叠表，
  当前是 simple case mapping，边界写进 `cpp/docs/stdlib-stage2.md`。
- **`Bytes` 上的切片/查找/拼接**：2.3 定的范围是「能拿、能相等、能打印、能看长度」，
  2.4 只加了与 `Text` 的双向转换，没扩 `Bytes` 自己的算法。
- **字素簇**（用户眼里的「一个字」）不打算做；文档里写清楚这一点。
