# Stage 2 minimal standard library

`import std/path` is not required yet: these builtins are globally available, following the existing collection builtin convention.

- `Path`: UTF-8 path value represented at runtime as text. `Path` is available as a builtin type; `import std/path` is not needed.
- `path_join(base: Text | Path, child: Text | Path) -> Path`: joins using `std::filesystem::path`; output separators are normalized to `/`.
- `path_name(path: Text | Path) -> Text`: returns the final path component.
- `env_get(name: Text | Path, fallback: Text | Path) -> Text`: returns the process environment value or the explicit fallback. It does not return `Option`.

## Text 操作（已落地）

Text 的长度和下标一律按**码点**算，和词法分析算列号的 `utf8.cpp` 逐字节对齐：
`text_len("你好") == 2`，而不是 6。非法字节按一个 U+FFFD 计。

- `text_len(text: Text | Path) -> Int`：码点个数。`len(...)` 只接受 List 和集合，不接受 Text。
- `text_slice(text: Text | Path, begin: Int, end: Int) -> Text`：码点区间 `[begin, end)`。
  越界**夹紧**：负数当 0，超过长度当串尾，`begin > end` 给空串。和 `list_get` 的 fallback
  是同一条立场——错误是值，不是中止。
- `text_contains(text: Text | Path, needle: Text | Path) -> Bool`：子串存在性。空串总在。
- `text_from_int(value: Int) -> Text`：整数转十进制文本，负数带 `-`。
- `text_to_int(text: Text | Path, fallback: Int) -> Int`：**严格**解析十进制整数。
  尾随空格、前导空格、`0x10`、空串、单独的 `+`/`-`、超出 64 位范围，全部返回 `fallback`。
  不用 `0` 冒充解析失败，因为 `0` 是合法值。

`text_from_int` 是插值缺的那一块：插值只接受 `Text`（`T0437`），所以
`"n={text_from_int(n)}"` 是让数字进文本的唯一写法——语言不做隐式 `toString`。

可运行样例见 [examples/text.ths](../../examples/text.ths)（34 条 example）。
底层 C ABI：`thesis_text_len` / `thesis_text_slice` / `thesis_text_contains` /
`thesis_text_from_int` / `thesis_text_int`，在 `runtime/collections.cpp`，全部走 `textNew`，
返回的 Text 带 `refs == 1`，由发射器的 `ownText` 接管。

Still pending: file read/write, directory iteration, path canonicalization/existence checks, `Result`-based I/O errors, command-line argument access, environment mutation, and `Option`-returning environment lookup. Path arguments are checked for non-null runtime pointers only; paths are not checked for existence or sandboxed.

Run the executable example with `thesis test ../examples/stdlib.ths` and the full suite with `ctest --test-dir build`.
