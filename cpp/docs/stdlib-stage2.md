# Stage 2 minimal standard library

`import std/path` is not required yet: these builtins are globally available, following the existing collection builtin convention.

- `Path`: UTF-8 path value represented at runtime as text. `Path` is available as a builtin type; `import std/path` is not needed.
- `path_join(base: Text | Path, child: Text | Path) -> Path`: joins using `std::filesystem::path`; output separators are normalized to `/`.
- `path_name(path: Text | Path) -> Text`: returns the final path component.
- `env_get(name: Text | Path) -> Option<Text>`: returns `Some(value)` for a set variable (including an empty value) and `None` for an unset one. There is no fallback parameter (1.9); use `match` to supply a default. Moving environment access behind an `Env` capability is work package 2.1.

## Text 操作（已落地）

Text 的长度和下标一律按**码点**算，和词法分析算列号的 `utf8.cpp` 逐字节对齐：
`text_len("你好") == 2`，而不是 6。非法字节按一个 U+FFFD 计。

- `text_len(text: Text | Path) -> Int`：码点个数。`len(...)` 只接受 List 和集合，不接受 Text。
- `text_slice(text: Text | Path, begin: Int, end: Int) -> Text`：码点区间 `[begin, end)`。
  越界**夹紧**：负数当 0，超过长度当串尾，`begin > end` 给空串。切片总是产出文本，
  所以不需要 `Option`；可能缺值的读取（`list_get`、`map_get`、`text_to_int`、`env_get`）才返回 `Option`。
- `text_contains(text: Text | Path, needle: Text | Path) -> Bool`：子串存在性。空串总在。
- `text_from_int(value: Int) -> Text`：整数转十进制文本，负数带 `-`。
- `text_to_int(text: Text | Path) -> Option<Int>`：**严格**解析十进制整数。
  尾随空格、前导空格、`0x10`、空串、单独的 `+`/`-`、超出 64 位范围，全部返回 `None`（1.9）。
  不用 `0` 冒充解析失败，因为 `0` 是合法值；成功是 `Some(n)`，用 `match` 拆开。

`text_from_int` 是插值缺的那一块：插值只接受 `Text`（`T0437`），所以
`"n={text_from_int(n)}"` 是让数字进文本的唯一写法——语言不做隐式 `toString`。

可运行样例见 [examples/text.ths](../../examples/text.ths)（34 条 example）。
底层 C ABI：`thesis_text_len` / `thesis_text_slice` / `thesis_text_contains` /
`thesis_text_from_int` / `thesis_text_parse_int`，在 `runtime/text.cpp`。
`thesis_text_parse_int(text, &out)` 成功返回 1 并写入 `out`、失败返回 0，由发射器包成
`Option<Int>`；返回 Text 的入口走 `textNew`，带 `refs == 1`，由发射器的 `ownText` 接管。

Still pending: file read/write, directory iteration, path canonicalization/existence checks, `Result`-based I/O errors, command-line argument access, and environment mutation. Path arguments are checked for non-null runtime pointers only; paths are not checked for existence or sandboxed.

Run the executable example with `thesis test ../examples/stdlib.ths` and the full suite with `ctest --test-dir build`.

## 文本算法（2.4 已落地）

可运行样例见 [examples/text_ops.ths](../../examples/text_ops.ths)（73 条 example），
运行期 C ABI 在 `runtime/text_ops.cpp`、头文件 `runtime/text_ops.h`。

### 边界：码点、字节、「字」是三件事

| 问题 | 答案 |
|---|---|
| `text_len` / `text_slice` / `text_find` 的 `/` 下标按什么算？ | **码点**。`text_len("你好") == 2`，不是 6 个字节。 |
| 那是不是用户看到的「一个字」？ | **不是**。一个 emoji 组合序列、一个带变音符号的字母，在码点层是好几个。语言里没有「字素簇」这个概念，也不假装有。 |
| 字节在哪里出现？ | 只有 `text_bytes` / `text_from_bytes` 和 `Bytes` 认识字节。两者之间的转换是唯一的边界。 |
| 非法 UTF-8 的文本怎么办？ | 运行期把每个非法字节当一个 U+FFFD 码点算（和 `utf8.cpp` 的列号一致），所以切片、查找、大小写不会互相矛盾。`text_from_bytes` 对非法输入给 `Result.Err(TextError.InvalidUtf8(at))`，`at` 是非法序列**起始**那个字节。 |

### 函数

| 函数 | 签名 | 边界 |
|---|---|---|
| `text_split` | `(s: Text, sep: Text) -> List<Text>` | 空 `sep` 不切（返回 `[s]`）；开头/结尾的分隔符各产生一个空串，所以 `text_join(text_split(s, sep), sep) == s` 恒成立 |
| `text_join` | `(parts: List<Text>, sep: Text) -> Text` | 先量总长再拷：一次分配，不是逐段拼接。空列表是空串 |
| `text_trim` | `(s: Text) -> Text` | 去两端的 Unicode White_Space（含全角空格 U+3000、NBSP） |
| `text_starts_with` / `text_ends_with` | `(s: Text, part: Text) -> Bool` | 空串是任何串的前后缀 |
| `text_find` | `(s: Text, part: Text) -> Option<Int>` | 结果按**码点**；空 `part` 恒为 `Some(0)` |
| `text_replace` | `(s: Text, from: Text, to: Text) -> Text` | 替换一切非重叠出现，不重扫替换出来的内容；空 `from` 不替换（否则会无限展开） |
| `text_upper` / `text_lower` | `(s: Text) -> Text` | **simple case mapping**：ASCII、Latin-1、Latin Extended-A 的成对映射、希腊字母、西里尔字母。不做 `ß -> SS` 这类全长映射 |
| `text_chars` | `(s: Text) -> List<Text>` | 每个码点一个 `Text`；`len(text_chars(s)) == text_len(s)` 恒成立 |
| `text_bytes` | `(s: Text) -> Bytes` | 原样字节，可以含 NUL |
| `text_from_bytes` | `(b: Bytes) -> Result<Text, TextError>` | 拒绝过度长编码、代理对、`> U+10FFFF`；`TextError.InvalidUtf8(at)` 带字节位置 |
| `text_from_bytes_range` | `(b: Bytes, from: Int, to: Int) -> Result<Text, TextError>` | 等价于 `text_from_bytes(bytes_slice(b, from, to))`，但不分配中间切片；错误位置相对切片 |

`TextError` 是预置枚举，和 `IoError` 一样按需注入：用户自己声明了同名枚举就用用户的。

### 拼接不再是 O(n²)

三种写法，三条路：

1. **插值 `"a{x}b"`** —— 每段一次 `thesis_concat`。模板的段数是编译期常量，够用。
2. **`a + b`（两边都不是我们能改的）** —— `thesis_concat` 另分配一份。正确，但不是最优。
3. **`s = s + x`（赋值回同一个名字）** —— 发射器把槽的所有权**移交**给
   `thesis_text_append_take`，运行期看到「当前只有我一个持有者、容量还够」就
   就地追加；不够时按几何级数另分配一块并释放旧的。所以循环里的拼接是**摊销 O(1)**，
   10 万次追加只发生常数次分配（`tests/text_runtime.cpp` 用分配次数钉住这一点）。

判据只有一个：**引用计数是不是 1**。有人共享时绝不就地改 —— 那等于改了别人的值。


## 列表与映射的读侧算法（2.5 已落地）

可运行样例见 [examples/list_ops.ths](../../examples/list_ops.ths)（55 条 example），
运行期在 `runtime/list_ops.cpp`、头文件 `runtime/list_ops.h`。

| 函数 | 签名 | 边界 |
|---|---|---|
| `list_slice` | `(xs: List<T>, from: Int, to: Int) -> List<T>` | 区间 `[from, to)`；越界**夹紧**（负数当 0、超过长度当尾部、`from > to` 给空列表），和 `text_slice` 同一套 |
| `list_concat` | `(a: List<T>, b: List<T>) -> List<T>` | 一次分配装两段；两个列表的元素类型必须相同 |
| `list_reverse` | `(xs: List<T>) -> List<T>` | 一次分配；逆两次回到原样 |
| `list_sort` | `(xs: List<T>) -> List<T>` | 只收 `Int` / `Float` / `Text`；`Float` 的 NaN 排在所有数**之前**（这是决定，不是继承来的语义）；**稳定** |
| `list_sort_by` | `(xs: List<T>, key: Fn<T> -> K) -> List<T>` | 键必须是 `Int` / `Float` / `Text`；**稳定** |
| `list_has` | `(xs: List<T>, v: T) -> Bool` | 用的就是 `==` 那条结构相等规则（编译器按元素类型生成相等函数），不会出现「`==` 说相等、`list_has` 说没有」 |
| `map_keys` / `map_values` | `(m: Map<K, V>) -> List<K>` / `List<V>` | 按**插入顺序**（1.8 定的 Map 顺序），每个元素各持一份引用 |

`list_sort` 的排序是自底向上的稳定归并；元素整块搬运，不动引用计数（排序是**置换**
所有权，不是复制值）。10 万个随机整数的结果和参考实现逐项一致、2 万个键的
`list_sort_by` 稳定性由 `tests/list_runtime.cpp` 钉住。

`xs = list_append(xs, v)` 的摊销 O(1) 属于 1.8（写时复制：只有一个持有者时原地改），
2.5 没有改动它，只加了读侧算法。

## `Bytes` 的按字节访问（2.6 的前置，已落地）

可运行样例见 [examples/bytes.ths](../../examples/bytes.ths)（27 条 example）。

| 函数 / 名字 | 签名 | 边界 |
|---|---|---|
| `Bytes` | 类型名 | 2.3 只在运行期用它；2.6 起它也是源码里能写的类型名 |
| `len` | `(b: Bytes) -> Int` | 给**字节数**。`len` 对 `Text` 给码点数，对 `List`/集合给元素个数 —— 同一个名字，三种「长度」，各不相同 |
| `bytes_at` | `(b: Bytes, i: Int) -> Option<Int>` | 0..255；越界是 `None`（没有 -1 哨兵） |
| `bytes_slice` | `(b: Bytes, from: Int, to: Int) -> Bytes` | 越界夹紧，和 `text_slice` 同一套规则。切在码点中间仍然是合法 `Bytes`，但 `text_from_bytes` 会拒绝它 |
| `text_from_codepoint` | `(cp: Int) -> Result<Text, TextError>` | 拒绝代理对与 `> U+10FFFF`；`\uXXXX` 这类转义要用它 |

**为什么需要这四个口。** JSON 要在 thesis 里写成线性时间的解析器，只有两条路：
在 `Text` 上逐码点扫（`text_slice` 每次都从头走，O(n²)），或者在字节上扫。
语言原来没有后者的入口——2.3 / 2.4 刻意只让 `Bytes` 承担「装任意字节 + 转换」。
2.6 把这条边界推开了最小的一步：读一个字节、切一段、看长度、由一个码点造字符。
没有加 `Bytes` 上的查找、拼接、可变写入。

## JSON（2.6）

[examples/json.ths](../../examples/json.ths) **既是库也是示例**：`Json` / `JsonError` /
`json_parse` / `json_text`，142 条 example 就是它的规格。没有用到任何编译器内建的
JSON 支持。

| 类型 | 定义 |
|---|---|
| `Json` | `Null` / `Boolean(Bool)` / `Number(Float)` / `String(Text)` / `Array(List<Json>)` / `Object(Map<Text, Json>)` |
| `JsonError` | `UnexpectedEnd` / `UnexpectedChar(at, found)` / `BadNumber(at)` / `BadEscape(at)` / `TooDeep(limit)` |

两个实现决定：

1. **按字节扫描。** `Text` 的下标是码点，`text_slice` 每次都从头走，逐字符扫描是
   O(n²)。解析器在 `Bytes` 上走，只在造字符串时回到 `Text`。
2. **游标靠返回值传。** 没有可变全局状态，也没有早返回；每一步「吃掉多少字节」
   用 `Step.At(值, 下一个下标)` 往上传。字符串转义用「先找下一个反斜杠」的循环
   加一层递归，所以单个字符串的代价是线性的。

边界：前导零（`01`）非法；`1.`、`1e`、`-` 非法；`\"` `\\` `\/` `\b` `\f` `\n`
`\r` `\t` `\uXXXX` 全部支持；代理对（`\uD83D\uDE00`）**不支持**，按 `BadEscape`
处理；深度超过 1000 返回 `TooDeep`，不是栈溢出。

### 流式读取：JSON Lines（2026-12-03）

[examples/jsonl.ths](../../examples/jsonl.ths) 逐行读，内存 O(单行)：

```text
pub fn json_stream_line(fs: Fs, reader: FileReader, buffered: Text, maxBytes: Int) -> Result<JsonLine, IoError>
pub enum JsonLine
  JsonLine(value: Json, error: Option<JsonError>, rest: Text, eof: Bool)
```

每次调用读**一条完整行**并解析，交回值、错误、还没消费的缓冲。下一次把 `rest`
传回去。缓冲由调用方持有 —— 和 `csv_stream_reader` 同一个理由（`FileReader` 的
游标记不住「已读过头」的字节）。

**为什么是一行一个文档，不是「大数组逐个元素」**：后者要求解析器在任意位置暂停并
把递归栈交给调用方，而这门语言没有生成器。代价是单个 4 GB 的数组仍要一次读进
内存 —— 与 `tabular.md` 里「资源是二等值」是同一处取舍。

**解析复用 `json_parse`**：一行就是一个完整文档，所以引号/转义/数字的规则不会
分叉成两份。空白行合法（解析成 `Null`），这与 JSON Lines 的通行约定一致。
