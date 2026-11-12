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
