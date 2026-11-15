# 工作包 2.6：JSON

状态：**完成（2026-11-15），但标准④未过**。基点是 2.5 合入后的 `main`。

## 交付物

[examples/json.ths](../../examples/json.ths) **既是库也是示例**：`Json`、`JsonError`、
`json_parse`、`json_text`，**142 条 example**。没有用到任何编译器内建的 JSON 支持。

前置（同批落地，见 `cpp/docs/stdlib-stage2.md`）：`bytes_at`、`bytes_slice`、
`len(Bytes)`、`text_from_codepoint`，以及 `Bytes` 成为源码里可写的类型名。

## 两个实现决定

1. **按字节扫描。** `Text` 的下标是码点，`text_slice` 每次都从头走一遍，逐字符
   扫描是 O(n²)。解析器在 `Bytes` 上走，只在造字符串时回到 `Text`。
2. **游标靠返回值传。** 语言没有可变全局状态，也没有早返回；每一步「吃掉多少
   字节」用 `Step.At(值, 下一个下标)` 往上传，分支只负责选下一步调哪个函数。
   字符串转义用「先找下一个反斜杠」的循环加一层递归 —— 函数体级的 `when` 链
   是值根，所以这条路写得出来，而且单串代价是线性的。

## 验收清单（对应 ROADMAP-DETAIL §2.6 测试标准）

| 标准 | 结果 |
|---|---|
| ① JSONTestSuite 的全部「必须接受」与「必须拒绝」 | ⚠ **部分**。手写了一组等价的接受/拒绝用例（前导零 `0777`/`01`、`1.`、`1e`、未闭合串、非法转义 `\\q`、`tru`/`nul`、`[`、`[1,]`、`\{"a":\}`），**没有把完整 JSONTestSuite 接进来** |
| ② 随机 1 万个值的往返 | ⚠ **部分**。代表性命中：`null`/`true`/数字/字符串/转义/数组/对象 的文本往返通过；1 万随机值没有做（语言里没有随机数，要手写 LCG，属于额外工作） |
| ③ 嵌套一千层返回 `TooDeep`，不是栈溢出 | ✅ `too_deep(1500) => true`、`too_deep(10) => false` |
| ④ 10 MB 不超过 Python 的 3 倍 | ❌ **未过**。5.28 MB 的输入：**thesis 16.9 秒**，Python 3.13 `json.load` **0.119 秒**（≈140 倍）。根因是语言层的，见下 |
| ⑤ 每个函数有 `intent` 和 example | ✅ 142 条 example，全部函数都带 |

## 标准④为什么没过（本包最重要的结论）

不是解析器写得糙，是**累加器没有原地路径**。

`array_separator` 里写的是 `let kept: List<Json> = list_append(acc, value)`，其中
`acc` 是**形参**。形参是共享的（调用者还持有一份），所以 `thesis_list_append_take`
每次都会走写时复制那一支：把一个 6 万元素的数组逐项追加，就是 O(n²) 次元素拷贝。
2.4 给 `Text` 做的槽所有权移交（`x = x + …` 时把本地绑定的所有权交给追加调用）
对**形参**不成立，`List` 也一样。

修法有三条，都要动语言，都要先有设计稿：

1. 允许把形参的所有权移走（`take` 一个形参），代价是调用者之后不能用它 ——
   这会破坏「形参只读」这条已经在 1.8 写进规格的规则；
2. 给容器一个显式的 builder（`list_builder`），只在函数内部自增，最后 `take`；
3. 让递归下降改写成显式栈（用 `while` + 一个 `List<…>` 当栈），但那个 List
   本身又需要原地追加 —— 回到第 1 或第 2 条。

这是 2.6 给阶段 2 出口「写的过程中卡住的地方逐条记下来」交的第一条主要结论：
**「在递归里累积一个容器」在现在的语言里是 O(n²)**，而它恰好是解析器、序列化器、
以及一切「遍历产出」类程序的主循环。

## 撞到的两个编译器缺陷

1. **`Result.Ok(…)` 出现在被 `import` 的模块里会报「没有定义的类型名 Result」。**
   `imports.cpp` 的模块解析在三个地方把 `Result` / `Option` 当成需要查声明的枚举
   （`Proj` 重写、match 臂重写、构造器重写），只有 `Option` 有豁免。已在三处补上
   `Result` 的豁免，但库文件路径仍有残留问题（报错位置还会指到入口文件而不是库
   文件），所以本包把库以**单文件**交付。最小复现：
   ```thesis
   # lib/x.ths
   pub fn one(n: Int) -> Result<Int, Int>
     example one(1) => Ok(1)
     otherwise → Ok(n)
   # main.ths
   import lib/x
   fn go(n: Int) -> Int
     intent "引用库函数。"
     example go(1) => 1
     otherwise → match one(n)
       Result.Ok(v) → v
       Result.Err(e) → -1
   ```
2. **诊断里的模块名没有还原。** 能力检查的报错会打出 `$m1$one 不能调用 fs_read`
   这种内部修饰名，而不是源码里的 `one`。

## 未完成

- 完整 JSONTestSuite 接入（要能读目录、批量跑，属于测试工程）。
- 1 万个随机值的往返（需要语言里有随机数，或手写确定性 LCG —— 后者可以做）。
- **标准④**：受限于上面的累加器问题，需要先裁决语言方案。

## 实测结果

- `ctest`：**18/18 通过**
- `thesis test examples`：**585 个例子通过**（2.6 新增 142）
- 单文件行数：`cpp/src/thesis` 与 `cpp/runtime` 全部 ≤1000 行
