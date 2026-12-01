<!-- 由 tools/gen_stdlib_docs.py 从 docs/stdlib/builtins.json 生成。不要手改。 -->

# 内建函数参考

thesis 内建函数的唯一事实来源。由 tools/gen_stdlib_docs.py 生成 builtins.md；cpp/tests/stdlib_docs.cpp 核对编译器名单、本文件与生成页三者一致，并把每条 example 放进合成 .ths 里跑 check 与 test。顶层 `prelude` 是给需要用户类型的条目（如 `json_decode`）准备的声明块。

每条给出签名、能力、一句话说明，以及至少一条 `调用 => 期望`。例子里的 `=>` 右边是**跑出来的值**：`cpp/tests/stdlib_docs.cpp` 会把每条例子放进合成的 `.ths` 里过 `thesis check` 与 `thesis test`。能力函数用 `fake_*` 代替真实环境（`fake_console()` / `fake_fs()` / `fake_env()` / `fake_clock(0)` / `fake_process()` / `fake_net()`）。返回资源句柄（`Listener` / `Connection`）或 `Bytes` 的条目写成 `Ok(<Listener>)` / `Ok(<Bytes>)` 这种形状：它们没有可打印的字面量（`T0475`；`Bytes` 没有字面量语法），那一格只是它在类型上的样子，具体断言由条目的 `probe` 把 `Result` 折成可打印的值完成。

共 148 条正文、43 个显式排除的名字。

## println

**签名**：`println(out: Console, text: Text) -> Unit`

**能力**：`Console`。以参数 `out: Console` 传入，调用方决定用真实环境还是 `fake_console()`。

**做什么**：把一行文本写到控制台。

**例子**：

```text
println(out, "hello") => ()
```

## eprintln

**签名**：`eprintln(out: Console, text: Text) -> Unit`

**能力**：`Console`。以参数 `out: Console` 传入，调用方决定用真实环境还是 `fake_console()`。

**做什么**：把一行文本写到标准错误（不混进 stdout）。

**例子**：

```text
eprintln(out, "warn") => ()
```

## read_line

**签名**：`read_line(out: Console) -> Option<Text>`

**能力**：`Console`。以参数 `out: Console` 传入，调用方决定用真实环境还是 `fake_console()`。

**做什么**：读一行输入；输入结束是 None，空行是 Some("")。

**例子**：

```text
read_line(out) => Some("hi")
```

## fs_read

**签名**：`fs_read(fs: Fs, path: Text) -> Result<Text, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：读整个文件为 Text；不是合法 UTF-8 是 Err。

**例子**：

```text
fs_read(fs, "a.txt") => Ok("hello")
```

## fs_read_bytes

**签名**：`fs_read_bytes(fs: Fs, path: Text) -> Result<Bytes, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：读整个文件为 Bytes，原样保留字节；文件不存在是 NotFound。

**例子**：

```text
fs_read_bytes(fs, "missing.txt") => Err(IoError.NotFound("missing.txt"))
```

## fs_write

**签名**：`fs_write(fs: Fs, path: Text, text: Text) -> Result<Unit, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：整文件写入（覆盖已有内容）；失败是具名错误。

**例子**：

```text
fs_write(fs, "a.txt", "hello") => Ok(())
```

## fs_append

**签名**：`fs_append(fs: Fs, path: Text, text: Text) -> Result<Unit, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：追加到文件末尾；文件不存在时创建。

**例子**：

```text
fs_append(fs, "a.txt", "cd") => Ok(())
```

## fs_list

**签名**：`fs_list(fs: Fs, dir: Text) -> Result<List<Text>, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：列目录里的文件名，按字节序；空目录是 Ok([])。

**例子**：

```text
fs_list(fs, "d") => Ok(["a.txt", "b.txt"])
```

## fs_exists

**签名**：`fs_exists(fs: Fs, path: Text) -> Bool`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：路径存在吗。这个问题本身不会失败，所以不返回 Result。

**例子**：

```text
fs_exists(fs, "a.txt") => true
fs_exists(fs, "a.txt") => false
```

## fs_open_read

**签名**：`fs_open_read(fs: Fs, path: Text) -> Result<FileReader, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：打开文件用于分段读；句柄用 fs_close 关闭。路径不存在是 NotFound。

**例子**：

```text
fs_open_read(fs, "a.txt") => Ok(<FileReader>)
```

## fs_open_write

**签名**：`fs_open_write(fs: Fs, path: Text) -> Result<FileWriter, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：打开文件用于流式写；已有内容被清空，文件不存在时创建。

**例子**：

```text
fs_open_write(fs, "a.txt") => Ok(<FileWriter>)
```

## fs_open_append

**签名**：`fs_open_append(fs: Fs, path: Text) -> Result<FileWriter, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：打开文件用于追加；已有内容保留，文件不存在时创建。

**例子**：

```text
fs_open_append(fs, "a.txt") => Ok(<FileWriter>)
```

## fs_read_chunk

**签名**：`fs_read_chunk(fs: Fs, reader: FileReader, max_bytes: Int) -> Result<Bytes, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：从当前偏移读至多 max_bytes 字节；0 字节表示 EOF（和 net_recv 一致），max_bytes <= 0 是 Invalid。

**例子**：

```text
fs_read_chunk(fs, reader, 100) => Ok(<5 bytes>)
```

## fs_read_line

**签名**：`fs_read_line(fs: Fs, reader: FileReader) -> Result<Option<Text>, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：读一行（不含换行）；EOF 是 Ok(None)，空行是 Ok(Some("")），非法 UTF-8 是 Err(Invalid)。

**例子**：

```text
fs_read_line(fs, reader) => Ok(Some("one"))
```

## fs_write_bytes

**签名**：`fs_write_bytes(fs: Fs, writer: FileWriter, bytes: Bytes) -> Result<Unit, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：把一段字节写到当前偏移；不要求单条记录原子，关闭时一定落盘。

**例子**：

```text
fs_write_bytes(fs, writer, text_bytes("hi")) => Ok(())
```

## fs_close

**签名**：`fs_close(fs: Fs, handle: FileReader) -> Unit`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：关闭读或写句柄；幂等，重复关闭是无操作（和 net_close 一致）。

**例子**：

```text
fs_close(fs, reader) => ()
```

## fs_remove

**签名**：`fs_remove(fs: Fs, path: Text) -> Result<Unit, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：删除文件或空目录；不存在是 NotFound。

**例子**：

```text
fs_remove(fs, "a.txt") => Ok(())
```

## fs_rename

**签名**：`fs_rename(fs: Fs, from: Text, to: Text) -> Result<Unit, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：改名或移动；源不存在是 NotFound。

**例子**：

```text
fs_rename(fs, "a.txt", "b.txt") => Ok(())
```

## fs_mkdir

**签名**：`fs_mkdir(fs: Fs, path: Text) -> Result<Unit, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：建目录；已存在不是错误。

**例子**：

```text
fs_mkdir(fs, "d") => Ok(())
```

## fs_stat

**签名**：`fs_stat(fs: Fs, path: Text) -> Result<FileStat, IoError>`

**能力**：`Fs`。以参数 `fs: Fs` 传入，调用方决定用真实环境还是 `fake_fs()`。

**做什么**：路径的大小与类型（目录的 size 是 0）；不存在是 NotFound。

**例子**：

```text
fs_stat(fs, "a.txt") => Ok(FileStat.FileStat(3, false))
```

## env_get

**签名**：`env_get(env: Env, name: Text) -> Option<Text>`

**能力**：`Env`。以参数 `env: Env` 传入，调用方决定用真实环境还是 `fake_env()`。

**做什么**：读环境变量；未设置是 None，设为空串是 Some("")。

**例子**：

```text
env_get(env, "MODE") => Some("fast")
env_get(env, "MODE") => None
```

## path_join

**签名**：`path_join(base: Text, child: Text) -> Path`

**能力**：无（纯函数）。

**做什么**：拼路径；输出的分隔符统一成 `/`。

**例子的静态类型**：`Text`

**例子**：

```text
path_name(path_join("a", "b")) => "b"
```

## path_name

**签名**：`path_name(path: Text) -> Text`

**能力**：无（纯函数）。

**做什么**：路径的最后一段。

**例子**：

```text
path_name("dir/file.ths") => "file.ths"
```

## path_match

**签名**：`path_match(pattern: Text, path: Text) -> Bool`

**能力**：无（纯函数）。

**做什么**：通配符匹配：`?` 一个码点、`*` 一段、`**` 跨分隔符；两种分隔符一视同仁。

**例子**：

```text
path_match(".llvm/clang+llvm-*", ".llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc") => true
```

## len

**签名**：`len(value: List<T> / Map<K, V> / Set<T> / Bytes) -> Int`

**能力**：无（纯函数）。

**做什么**：元素个数；对 Bytes 是字节数。它不接受 Text（Text 用 text_len，按码点算）。

**例子**：

```text
len([1, 2, 3]) => 3
len(text_bytes("你好")) => 6
```

## list_get

**签名**：`list_get(xs: List<T>, index: Int) -> Option<T>`

**能力**：无（纯函数）。

**做什么**：按下标读；越界是 None，没有哨兵。

**例子的静态类型**：`Option<Text>`

**例子**：

```text
list_get(["a", "b"], 1) => Some("b")
list_get(["a"], 9) => None
```

## list_append

**签名**：`list_append(xs: List<T>, value: T) -> List<T>`

**能力**：无（纯函数）。

**做什么**：追加一个元素，返回新列表；写在赋值右侧时唯一持有者就地增长。

**例子的静态类型**：`List<Int>`

**例子**：

```text
list_append([1], 2) => [1, 2]
```

## list_set

**签名**：`list_set(xs: List<T>, index: Int, value: T) -> List<T>`

**能力**：无（纯函数）。

**做什么**：替换一个下标，返回新列表；越界时原样返回。

**例子的静态类型**：`List<Int>`

**例子**：

```text
list_set([1, 2], 0, 9) => [9, 2]
list_set([1, 2], 9, 7) => [1, 2]
```

## list_slice

**签名**：`list_slice(xs: List<T>, from: Int, to: Int) -> List<T>`

**能力**：无（纯函数）。

**做什么**：取 `[from, to)`；越界夹紧，from > to 给空列表。

**例子的静态类型**：`List<Int>`

**例子**：

```text
list_slice([1, 2, 3, 4], 1, 3) => [2, 3]
```

## list_concat

**签名**：`list_concat(left: List<T>, right: List<T>) -> List<T>`

**能力**：无（纯函数）。

**做什么**：把两个同元素类型的列表接成一个新列表。

**例子的静态类型**：`List<Int>`

**例子**：

```text
list_concat([1], [2, 3]) => [1, 2, 3]
```

## list_reverse

**签名**：`list_reverse(xs: List<T>) -> List<T>`

**能力**：无（纯函数）。

**做什么**：反转列表，返回新列表。

**例子的静态类型**：`List<Int>`

**例子**：

```text
list_reverse([1, 2, 3]) => [3, 2, 1]
```

## list_sort

**签名**：`list_sort(xs: List<T>) -> List<T>`

**能力**：无（纯函数）。

**做什么**：稳定排序；只收 Int、Float、Text。

**例子的静态类型**：`List<Int>`

**例子**：

```text
list_sort([3, 1, 2]) => [1, 2, 3]
```

## list_sort_by

**签名**：`list_sort_by(xs: List<T>, key: Fn<T> -> K) -> List<T>`

**能力**：无（纯函数）。

**做什么**：按 key 稳定排序；键必须是 Int、Float 或 Text。

**例子的静态类型**：`List<Int>`

**例子**：

```text
list_sort_by([3, 1, 2], |x: Int| → x) => [1, 2, 3]
```

## list_has

**签名**：`list_has(xs: List<T>, value: T) -> Bool`

**能力**：无（纯函数）。

**做什么**：按 `==` 的结构相等规则判断元素是否存在。

**例子**：

```text
list_has(["a", "b"], "b") => true
```

## map_keys

**签名**：`map_keys(m: Map<K, V>) -> List<K>`

**能力**：无（纯函数）。

**做什么**：按插入顺序返回键。

**例子的静态类型**：`List<Text>`

**例子**：

```text
map_keys(map_new("a", 1)) => ["a"]
```

## map_values

**签名**：`map_values(m: Map<K, V>) -> List<V>`

**能力**：无（纯函数）。

**做什么**：按插入顺序返回值。

**例子的静态类型**：`List<Int>`

**例子**：

```text
map_values(map_new("a", 7)) => [7]
```

## map_new

**签名**：`map_new() -> Map<K, V>`

**能力**：无（纯函数）。

**做什么**：空 Map；类型来自注解、上下文或一个样本（map_new(k, v)）。

**例子的静态类型**：`Int`

**例子**：

```text
len(map_new("a", 1)) => 1
```

## map_put

**签名**：`map_put(m: Map<K, V>, key: K, value: V) -> Map<K, V>`

**能力**：无（纯函数）。

**做什么**：写入一个键，返回新 Map；同键覆盖并保持位置。

**例子的静态类型**：`Map<Text, Int>`

**例子**：

```text
map_put(map_new(), "a", 1) => map_new("a", 1)
```

## map_remove

**签名**：`map_remove(m: Map<K, V>, key: K) -> Map<K, V>`

**能力**：无（纯函数）。

**做什么**：删掉一个键，返回新 Map；键不存在时原样返回。

**例子的静态类型**：`Map<Text, Int>`

**例子**：

```text
map_remove(map_new("a", 1), "a") => map_new()
```

## map_has

**签名**：`map_has(m: Map<K, V>, key: K) -> Bool`

**能力**：无（纯函数）。

**做什么**：键在不在。

**例子**：

```text
map_has(map_new("a", 1), "a") => true
```

## map_get

**签名**：`map_get(m: Map<K, V>, key: K) -> Option<V>`

**能力**：无（纯函数）。

**做什么**：按键读值；键不存在是 None。

**例子的静态类型**：`Option<Int>`

**例子**：

```text
map_get(map_new("a", 1), "a") => Some(1)
map_get(map_new("a", 1), "b") => None
```

## set_new

**签名**：`set_new() -> Set<T>`

**能力**：无（纯函数）。

**做什么**：空 Set；类型来自注解、上下文或一个样本（set_new(v)）。

**例子的静态类型**：`Int`

**例子**：

```text
len(set_new(1)) => 1
```

## set_add

**签名**：`set_add(s: Set<T>, value: T) -> Set<T>`

**能力**：无（纯函数）。

**做什么**：加入一个元素，返回新 Set；重复加入不产生新元素。

**例子的静态类型**：`Set<Int>`

**例子**：

```text
set_add(set_new(), 1) => set_new(1)
```

## set_remove

**签名**：`set_remove(s: Set<T>, value: T) -> Set<T>`

**能力**：无（纯函数）。

**做什么**：删掉一个元素，返回新 Set；不存在时原样返回。

**例子的静态类型**：`Set<Int>`

**例子**：

```text
set_remove(set_new(1), 1) => set_new()
```

## set_has

**签名**：`set_has(s: Set<T>, value: T) -> Bool`

**能力**：无（纯函数）。

**做什么**：元素在不在。

**例子**：

```text
set_has(set_new(1), 1) => true
```

## text_len

**签名**：`text_len(text: Text) -> Int`

**能力**：无（纯函数）。

**做什么**：码点个数：text_len("你好") 是 2，不是 6 个字节。

**例子**：

```text
text_len("你好") => 2
```

## text_slice

**签名**：`text_slice(text: Text, begin: Int, end: Int) -> Text`

**能力**：无（纯函数）。

**做什么**：按码点取 `[begin, end)`；越界夹紧，begin > end 给空串。

**例子**：

```text
text_slice("abcdef", 1, 3) => "bc"
```

## text_contains

**签名**：`text_contains(text: Text, part: Text) -> Bool`

**能力**：无（纯函数）。

**做什么**：子串存在性；空串总在。

**例子**：

```text
text_contains("hello", "ell") => true
```

## text_from_int

**签名**：`text_from_int(value: Int) -> Text`

**能力**：无（纯函数）。

**做什么**：整数转十进制文本；负数带 `-`。

**例子**：

```text
text_from_int(-12) => "-12"
```

## text_to_int

**签名**：`text_to_int(text: Text) -> Option<Int>`

**能力**：无（纯函数）。

**做什么**：严格解析十进制整数；空白、0x、超出 64 位都是 None。

**例子**：

```text
text_to_int("42") => Some(42)
text_to_int(" 42") => None
```

## text_lines

**签名**：`text_lines(text: Text) -> List<Text>`

**能力**：无（纯函数）。

**做什么**：按 \n 切行，\r\n 算一个分隔符，末尾换行不产生空行。

**例子**：

```text
text_lines("a\nb\n") => ["a", "b"]
```

## text_split

**签名**：`text_split(text: Text, sep: Text) -> List<Text>`

**能力**：无（纯函数）。

**做什么**：按分隔符切开；空分隔符不切，开头和结尾的分隔符各产生一个空串。

**例子**：

```text
text_split("a,b", ",") => ["a", "b"]
```

## text_join

**签名**：`text_join(parts: List<Text>, sep: Text) -> Text`

**能力**：无（纯函数）。

**做什么**：用分隔符把若干段接起来；空列表是空串。

**例子**：

```text
text_join(["a", "b"], "-") => "a-b"
```

## text_trim

**签名**：`text_trim(text: Text) -> Text`

**能力**：无（纯函数）。

**做什么**：去掉两端的 Unicode White_Space。

**例子**：

```text
text_trim("  hi\t") => "hi"
```

## text_starts_with

**签名**：`text_starts_with(text: Text, part: Text) -> Bool`

**能力**：无（纯函数）。

**做什么**：前缀判断；空串是任何串的前缀。

**例子**：

```text
text_starts_with("hello", "he") => true
```

## text_ends_with

**签名**：`text_ends_with(text: Text, part: Text) -> Bool`

**能力**：无（纯函数）。

**做什么**：后缀判断；空串是任何串的后缀。

**例子**：

```text
text_ends_with("hello", "lo") => true
```

## text_find

**签名**：`text_find(text: Text, part: Text) -> Option<Int>`

**能力**：无（纯函数）。

**做什么**：第一次出现的位置，按码点算；找不到是 None。

**例子**：

```text
text_find("hello", "ll") => Some(2)
text_find("hello", "z") => None
```

## text_replace

**签名**：`text_replace(text: Text, from: Text, to: Text) -> Text`

**能力**：无（纯函数）。

**做什么**：替换一切非重叠出现；空 from 不替换。

**例子**：

```text
text_replace("a-b-a", "a", "x") => "x-b-x"
```

## text_upper

**签名**：`text_upper(text: Text) -> Text`

**能力**：无（纯函数）。

**做什么**：转大写，用 simple case mapping（不做 ß → SS 这类全长映射）。

**例子**：

```text
text_upper("abc") => "ABC"
```

## text_lower

**签名**：`text_lower(text: Text) -> Text`

**能力**：无（纯函数）。

**做什么**：转小写，规则同 text_upper。

**例子**：

```text
text_lower("ABC") => "abc"
```

## text_chars

**签名**：`text_chars(text: Text) -> List<Text>`

**能力**：无（纯函数）。

**做什么**：每个码点一个 Text；个数等于 text_len。

**例子**：

```text
text_chars("ab") => ["a", "b"]
```

## text_bytes

**签名**：`text_bytes(text: Text) -> Bytes`

**能力**：无（纯函数）。

**做什么**：原样取文本的字节，可以含 NUL；这是 Text 与 Bytes 的唯一边界。

**例子的静态类型**：`Int`

**例子**：

```text
len(text_bytes("abc")) => 3
len(text_bytes("你好")) => 6
```

## text_from_bytes

**签名**：`text_from_bytes(bytes: Bytes) -> Result<Text, TextError>`

**能力**：无（纯函数）。

**做什么**：把字节解成 UTF-8 文本；非法序列是 InvalidUtf8(at)。

**例子**：

```text
text_from_bytes(text_bytes("abc")) => Ok("abc")
```

## text_from_bytes_range

**签名**：`text_from_bytes_range(bytes: Bytes, from: Int, to: Int) -> Result<Text, TextError>`

**能力**：无（纯函数）。

**做什么**：把夹紧后的字节区间 `[from, to)` 解成 UTF-8 文本，不分配中间切片；InvalidUtf8(at) 的下标相对于该区间。

**例子**：

```text
text_from_bytes_range(text_bytes("a你好z"), 1, 7) => Ok("你好")
text_from_bytes_range(text_bytes("abc"), -1, 9) => Ok("abc")
text_from_bytes_range(text_bytes("abc"), 2, 1) => Ok("")
text_from_bytes_range(text_bytes("ab你"), 1, 4) => Err(TextError.InvalidUtf8(1))
```

## bytes_at

**签名**：`bytes_at(bytes: Bytes, index: Int) -> Option<Int>`

**能力**：无（纯函数）。

**做什么**：读一个字节（0..255）；越界是 None。

**例子**：

```text
bytes_at(text_bytes("AB"), 1) => Some(66)
bytes_at(text_bytes("A"), 9) => None
```

## bytes_from_list

**签名**：`bytes_from_list(values: List<Int>) -> Option<Bytes>`

**能力**：无（纯函数）。

**做什么**：把一串 0..255 的整数当成字节拼起来；任一元素越界给 None（不截断）。

**例子的静态类型**：`Bool`

**例子**：

```text
bytes_from_list([65]) == bytes_from_list([65]) => true
bytes_from_list([65]) == bytes_from_list([66]) => false
bytes_from_list([256]) == bytes_from_list([65]) => false
```

## int_and

**签名**：`int_and(a: Int, b: Int) -> Int`

**能力**：无（纯函数）。

**做什么**：按位与。

**例子**：

```text
int_and(12, 10) => 8
```

## int_or

**签名**：`int_or(a: Int, b: Int) -> Int`

**能力**：无（纯函数）。

**做什么**：按位或。

**例子**：

```text
int_or(12, 10) => 14
```

## int_xor

**签名**：`int_xor(a: Int, b: Int) -> Int`

**能力**：无（纯函数）。

**做什么**：按位异或。

**例子**：

```text
int_xor(12, 10) => 6
```

## int_not

**签名**：`int_not(value: Int) -> Int`

**能力**：无（纯函数）。

**做什么**：按位取反（结果仍是 i64 二补码）。

**例子**：

```text
int_not(0) => -1
int_not(-1) => 0
```

## int_shl

**签名**：`int_shl(value: Int, bits: Int) -> Int`

**能力**：无（纯函数）。

**做什么**：左移。移位数不在 0..63 时给 0（不是未定义）。

**例子**：

```text
int_shl(1, 4) => 16
int_shl(1, 64) => 0
```

## int_shr

**签名**：`int_shr(value: Int, bits: Int) -> Int`

**能力**：无（纯函数）。

**做什么**：算术右移，符号位跟着走。移位数不在 0..63 时给移光的结果（负数 -1，非负 0）。

**例子**：

```text
int_shr(-8, 1) => -4
int_shr(-8, 64) => -1
```

## bytes_slice

**签名**：`bytes_slice(bytes: Bytes, from: Int, to: Int) -> Bytes`

**能力**：无（纯函数）。

**做什么**：取字节区间 `[from, to)`；越界夹紧。

**例子的静态类型**：`Int`

**例子**：

```text
len(bytes_slice(text_bytes("abcdef"), 1, 3)) => 2
```

## text_from_codepoint

**签名**：`text_from_codepoint(cp: Int) -> Result<Text, TextError>`

**能力**：无（纯函数）。

**做什么**：由一个码点造一个字符；代理对与超出 U+10FFFF 是错误。

**例子**：

```text
text_from_codepoint(65) => Ok("A")
```

## float_from_int

**签名**：`float_from_int(value: Int) -> Float`

**能力**：无（纯函数）。

**做什么**：Int 转 Float（显式转换，没有隐式提升）。

**例子**：

```text
float_from_int(2) => 2.0
```

## int_from_float

**签名**：`int_from_float(value: Float) -> Option<Int>`

**能力**：无（纯函数）。

**做什么**：向零截断；NaN、无穷、超出 i64 范围都是 None。

**例子**：

```text
int_from_float(3.9) => Some(3)
int_from_float(1.0 / 0.0) => None
```

## text_from_float

**签名**：`text_from_float(value: Float) -> Text`

**能力**：无（纯函数）。

**做什么**：打印能读回同一有限值的最短文本；正负零保留符号。

**例子**：

```text
text_from_float(1.5) => "1.5"
text_from_float(-0.0) => "-0"
```

## text_to_float

**签名**：`text_to_float(text: Text) -> Option<Float>`

**能力**：无（纯函数）。

**做什么**：严格解析十进制浮点；空格、尾随垃圾、溢出都是 None。

**例子**：

```text
text_to_float("1e3") => Some(1000.0)
text_to_float(" 1.5") => None
```

## run_process

**签名**：`run_process(proc: Process, command: Text) -> Result<ProcessOutput, ProcessError>`

**能力**：`Process`。以参数 `proc: Process` 传入，调用方决定用真实环境还是 `fake_process()`。

**做什么**：经 shell 跑一条命令，分开捕获退出码、stdout、stderr；非零退出码是 Ok。

**例子**：

```text
run_process(proc, "echo hi") => Ok(ProcessOutput.ProcessOutput("echo hi", 0, "hi\n", ""))
```

## now_seconds

**签名**：`now_seconds(clock: Clock) -> Int`

**能力**：`Clock`。以参数 `clock: Clock` 传入，调用方决定用真实环境还是 `fake_clock()`。

**做什么**：Unix 秒。

**例子**：

```text
now_seconds(clock) => 1000
```

## now_millis

**签名**：`now_millis(clock: Clock) -> Int`

**能力**：`Clock`。以参数 `clock: Clock` 传入，调用方决定用真实环境还是 `fake_clock()`。

**做什么**：Unix 毫秒。

**例子**：

```text
now_millis(clock) => 1000000
```

## sleep_seconds

**签名**：`sleep_seconds(clock: Clock, seconds: Int) -> Int`

**能力**：`Clock`。以参数 `clock: Clock` 传入，调用方决定用真实环境还是 `fake_clock()`。

**做什么**：睡 seconds 秒，返回睡醒后的读数（返回值让它可以当语句用）。

**例子**：

```text
sleep_seconds(clock, 2) => 7
```

## format_time

**签名**：`format_time(clock: Clock, epoch_seconds: Int, format: Text) -> Result<Text, TimeError>`

**能力**：`Clock`。以参数 `clock: Clock` 传入，调用方决定用真实环境还是 `fake_clock()`。

**做什么**：按 strftime 格式打印一个 Unix 秒；假 Clock 让结果与墙上时钟无关。

**例子**：

```text
format_time(clock, 0, "%Y-%m-%d") => Ok("1970-01-01")
```

## net_listen

**签名**：`net_listen(net: Net, host: Text, port: Int) -> Result<Listener, NetError>`

**能力**：`Net`。以参数 `net: Net` 传入，调用方决定用真实环境还是 `fake_net()`。

**做什么**：绑定并监听一个 IPv4 TCP 端口；host 为空串或 0.0.0.0 表示所有网卡，port 为 0 时让内核挑一个临时端口（用 net_local_port 读回来）。返回的监听句柄由 net_close 释放。

**例子**：

```text
net_listen(net, "127.0.0.1", 0) => Ok(<Listener>)
```

## net_local_port

**签名**：`net_local_port(net: Net, listener: Listener) -> Result<Int, NetError>`

**能力**：`Net`。以参数 `net: Net` 传入，调用方决定用真实环境还是 `fake_net()`。

**做什么**：监听套接字 bind 之后的真实端口；port 传 0 时这是唯一知道内核挑了哪个端口的办法。假网络上的监听固定回报 40000。

**例子的静态类型**：`Result<Int, NetError>`

**例子**：

```text
net_local_port(net, fake_net_listener(8080)) => Ok(8080)
```

## net_accept

**签名**：`net_accept(net: Net, listener: Listener) -> Result<Connection, NetError>`

**能力**：`Net`。以参数 `net: Net` 传入，调用方决定用真实环境还是 `fake_net()`。

**做什么**：阻塞地等一条进来的连接，返回的 Connection 由调用者 net_close。假网络的 accept 队列空了给 Err(Closed)——这就是服务器循环的确定性终止条件。

**例子**：

```text
net_accept(net, fake_net_listener(0)) => Err(NetError.Closed)
```

## net_connect

**签名**：`net_connect(net: Net, host: Text, port: Int) -> Result<Connection, NetError>`

**能力**：`Net`。以参数 `net: Net` 传入，调用方决定用真实环境还是 `fake_net()`。

**做什么**：阻塞地连一个 IPv4 TCP 主机（host 走 getaddrinfo）；连不上是 ConnectFailed，解析不了是 ResolveFailed。假网络上总是成功，且返回的连接读起来立刻是 EOF。

**例子**：

```text
net_connect(net, "example.com", 80) => Ok(<Connection>)
```

## net_send

**签名**：`net_send(net: Net, conn: Connection, bytes: Bytes) -> Result<Int, NetError>`

**能力**：`Net`。以参数 `net: Net` 传入，调用方决定用真实环境还是 `fake_net()`。

**做什么**：阻塞地把整段字节写完，返回写出的字节数；文本先过 text_bytes。

**例子的静态类型**：`Result<Int, NetError>`

**例子**：

```text
net_send(net, fake_net_connection("hello"), text_bytes("pong")) => Ok(4)
```

## net_recv

**签名**：`net_recv(net: Net, conn: Connection, max_bytes: Int) -> Result<Bytes, NetError>`

**能力**：`Net`。以参数 `net: Net` 传入，调用方决定用真实环境还是 `fake_net()`。

**做什么**：阻塞地读最多 max_bytes 字节。读到 0 字节不是错误：Ok(b"") 表示对端关了写端；max_bytes <= 0 才是 Err(RecvFailed)。

**例子**：

```text
net_recv(net, fake_net_connection("ping"), 4) => Ok(<Bytes>)
```

## net_close

**签名**：`net_close(net: Net, handle: Listener) -> Unit`

**能力**：`Net`。以参数 `net: Net` 传入，调用方决定用真实环境还是 `fake_net()`。

**做什么**：关闭监听或连接句柄（第二个形参接受 Listener 或 Connection），幂等：关一个已经关掉的句柄是空操作。不返回 Result——关不掉只发生在操作系统层面，那时程序也快没了。

**例子**：

```text
net_close(net, fake_net_listener(0)) => ()
```

## http_get

**签名**：`http_get(net: Net, url: Text) -> Result<HttpResponse, HttpError>`

**能力**：`Net`。以参数 `net: Net` 传入，调用方决定用真实环境还是 `fake_net()`。

**做什么**：发送HTTP/HTTPS GET，完整且边界明确的响应可复用连接；池最多64条连接、每origin最多8条、空闲最多32条且30秒过期。死空闲连接只对GET重连一次，POST不自动重发。响应上限8 MiB，协议歧义报BadResponse。HTTPS默认验证证书。

**例子**：

```text
http_get(net, "http://example.com/") => Ok(<HttpResponse>)
http_get(net, "http://example.com/missing") => Err(HttpError.Connect(…))
```

## http_post

**签名**：`http_post(net: Net, url: Text, body: Text, content_type: Text) -> Result<HttpResponse, HttpError>`

**能力**：`Net`。以参数 `net: Net` 传入，调用方决定用真实环境还是 `fake_net()`。

**做什么**：发送HTTP/HTTPS POST，正文和Content-Type显式传入。连接池、响应上限及协议检查与http_get相同；发送失败或死连接不会自动重发POST。

**例子**：

```text
http_post(net, "http://example.com/submit", "hello", "text/plain") => Ok(<HttpResponse>)
```

## decimal_from_text

**签名**：`decimal_from_text(text: Text) -> Option<Decimal>`

**能力**：无（纯函数）。

**做什么**：解析十进制文本；整串消费，超过 4 位小数是 None。

**例子**：

```text
decimal_from_text("1.25") => Some(decimal_unwrap(decimal_from_text("1.25")))
decimal_from_text("1.25000") => None
```

## decimal_from_int

**签名**：`decimal_from_int(value: Int) -> Option<Decimal>`

**能力**：无（纯函数）。

**做什么**：整数转 Decimal；|n| > 1e14 时是 None。

**例子**：

```text
decimal_from_int(3) => Some(decimal_unwrap(decimal_from_text("3")))
```

## text_from_decimal

**签名**：`text_from_decimal(value: Decimal) -> Text`

**能力**：无（纯函数）。

**做什么**：打印 Decimal：固定 4 位小数，没有负零。

**例子**：

```text
text_from_decimal(decimal_unwrap(decimal_from_text("-0.5"))) => "-0.5000"
```

## int_from_decimal

**签名**：`int_from_decimal(value: Decimal) -> Option<Int>`

**能力**：无（纯函数）。

**做什么**：向零截断成 Int。

**例子**：

```text
int_from_decimal(decimal_unwrap(decimal_from_text("1.9"))) => Some(1)
```

## decimal_round

**签名**：`decimal_round(value: Decimal, places: Int) -> Decimal`

**能力**：无（纯函数）。

**做什么**：保留 places 位小数（0..4），四舍五入、远离零；超出范围原样返回。

**例子的静态类型**：`Text`

**例子**：

```text
text_from_decimal(decimal_round(decimal_unwrap(decimal_from_text("0.6650")), 2)) => "0.6700"
```

## decimal_unwrap

**签名**：`decimal_unwrap(value: Option<Decimal>) -> Decimal`

**能力**：无（纯函数）。

**做什么**：把 Some 取出来，None 是运行期陷阱；只用来写编译期已知能构造的常量。

**例子的静态类型**：`Text`

**例子**：

```text
text_from_decimal(decimal_unwrap(decimal_from_text("1.25"))) => "1.2500"
```

## bigint_from_int

**签名**：`bigint_from_int(value: Int) -> BigInt`

**能力**：无（纯函数）。

**做什么**：精确转成任意精度整数。

**例子的静态类型**：`Text`

**例子**：

```text
text_from_bigint(bigint_from_int(123)) => "123"
```

## bigint_from_text

**签名**：`bigint_from_text(text: Text) -> Option<BigInt>`

**能力**：无（纯函数）。

**做什么**：解析可选符号的十进制；不是数字是 None。

**例子的静态类型**：`Text`

**例子**：

```text
text_from_bigint(bigint_unwrap(bigint_from_text("123"))) => "123"
```

## text_from_bigint

**签名**：`text_from_bigint(value: BigInt) -> Text`

**能力**：无（纯函数）。

**做什么**：最短十进制写法；零是 "0"。

**例子**：

```text
text_from_bigint(bigint_unwrap(bigint_from_text("-45"))) => "-45"
```

## bigint_to_int

**签名**：`bigint_to_int(value: BigInt) -> Option<Int>`

**能力**：无（纯函数）。

**做什么**：装得进 i64 才有值。

**例子**：

```text
bigint_to_int(bigint_unwrap(bigint_from_text("42"))) => Some(42)
```

## bigint_add

**签名**：`bigint_add(left: BigInt, right: BigInt) -> BigInt`

**能力**：无（纯函数）。

**做什么**：精确加法，永不溢出。

**例子的静态类型**：`Text`

**例子**：

```text
text_from_bigint(bigint_add(bigint_unwrap(bigint_from_text("2")), bigint_unwrap(bigint_from_text("3")))) => "5"
```

## bigint_sub

**签名**：`bigint_sub(left: BigInt, right: BigInt) -> BigInt`

**能力**：无（纯函数）。

**做什么**：精确减法，永不溢出。

**例子的静态类型**：`Text`

**例子**：

```text
text_from_bigint(bigint_sub(bigint_unwrap(bigint_from_text("2")), bigint_unwrap(bigint_from_text("5")))) => "-3"
```

## bigint_mul

**签名**：`bigint_mul(left: BigInt, right: BigInt) -> BigInt`

**能力**：无（纯函数）。

**做什么**：精确乘法，永不溢出。

**例子的静态类型**：`Text`

**例子**：

```text
text_from_bigint(bigint_mul(bigint_unwrap(bigint_from_text("123")), bigint_unwrap(bigint_from_text("456")))) => "56088"
```

## bigint_div

**签名**：`bigint_div(left: BigInt, right: BigInt) -> Result<BigInt, BigIntError>`

**能力**：无（纯函数）。

**做什么**：向零截断的整数除法；除零是 Err(BigIntError.DivideByZero)，不是陷阱。

**例子**：

```text
bigint_div(bigint_unwrap(bigint_from_text("1")), bigint_unwrap(bigint_from_text("0"))) => Err(BigIntError.DivideByZero)
bigint_div(bigint_unwrap(bigint_from_text("7")), bigint_unwrap(bigint_from_text("2"))) => Ok(bigint_unwrap(bigint_from_text("3")))
```

## bigint_rem

**签名**：`bigint_rem(left: BigInt, right: BigInt) -> Result<BigInt, BigIntError>`

**能力**：无（纯函数）。

**做什么**：余数，符号跟被除数；除零是值。

**例子**：

```text
bigint_rem(bigint_unwrap(bigint_from_text("7")), bigint_unwrap(bigint_from_text("2"))) => Ok(bigint_unwrap(bigint_from_text("1")))
```

## bigint_negate

**签名**：`bigint_negate(value: BigInt) -> BigInt`

**能力**：无（纯函数）。

**做什么**：取相反数。

**例子的静态类型**：`Text`

**例子**：

```text
text_from_bigint(bigint_negate(bigint_unwrap(bigint_from_text("7")))) => "-7"
```

## bigint_compare

**签名**：`bigint_compare(left: BigInt, right: BigInt) -> Int`

**能力**：无（纯函数）。

**做什么**：比较：小于给 -1，等于给 0，大于给 1。

**例子**：

```text
bigint_compare(bigint_unwrap(bigint_from_text("2")), bigint_unwrap(bigint_from_text("5"))) => -1
```

## bigint_unwrap

**签名**：`bigint_unwrap(value: Option<BigInt>) -> BigInt`

**能力**：无（纯函数）。

**做什么**：把 Some 取出来，None 是运行期陷阱；用途同 decimal_unwrap。

**例子的静态类型**：`Text`

**例子**：

```text
text_from_bigint(bigint_unwrap(bigint_from_text("9"))) => "9"
```

## floatarray_new

**签名**：`floatarray_new(count: Int, value: Float) -> FloatArray`

**能力**：无（纯函数）。

**做什么**：定长全值数组；count < 0 视为 0。

**例子的静态类型**：`Float`

**例子**：

```text
floatarray_sum(floatarray_new(3, 2.0)) => 6.0
```

## floatarray_from_list

**签名**：`floatarray_from_list(xs: List<Float>) -> FloatArray`

**能力**：无（纯函数）。

**做什么**：从 List<Float> 拷贝出连续的 double 数组。

**例子的静态类型**：`Float`

**例子**：

```text
floatarray_sum(floatarray_from_list([1.5, 2.5])) => 4.0
```

## floatarray_to_list

**签名**：`floatarray_to_list(xs: FloatArray) -> List<Float>`

**能力**：无（纯函数）。

**做什么**：拷贝回 List<Float>。

**例子**：

```text
floatarray_to_list(floatarray_from_list([1.5, 2.0])) => [1.5, 2.0]
```

## floatarray_get

**签名**：`floatarray_get(xs: FloatArray, index: Int) -> Option<Float>`

**能力**：无（纯函数）。

**做什么**：按下标读；越界是 None。

**例子**：

```text
floatarray_get(floatarray_from_list([1.5, 2.5]), 1) => Some(2.5)
```

## floatarray_set

**签名**：`floatarray_set(xs: FloatArray, index: Int, value: Float) -> FloatArray`

**能力**：无（纯函数）。

**做什么**：替换一个元素，返回新值；越界时原样返回。

**例子的静态类型**：`Float`

**例子**：

```text
floatarray_sum(floatarray_set(floatarray_from_list([1.0, 2.0]), 0, 4.0)) => 6.0
```

## floatarray_slice

**签名**：`floatarray_slice(xs: FloatArray, from: Int, to: Int) -> FloatArray`

**能力**：无（纯函数）。

**做什么**：取 `[from, to)`，越界夹紧，和 list_slice 同一套规则。

**例子的静态类型**：`Float`

**例子**：

```text
floatarray_sum(floatarray_slice(floatarray_from_list([1.0, 2.0, 3.0]), 1, 3)) => 5.0
```

## floatarray_sum

**签名**：`floatarray_sum(xs: FloatArray) -> Float`

**能力**：无（纯函数）。

**做什么**：从左到右顺序累加（不做归约，答案因此确定）。

**例子**：

```text
floatarray_sum(floatarray_from_list([1.0, 2.0, 3.0])) => 6.0
```

## floatarray_mean

**签名**：`floatarray_mean(xs: FloatArray) -> Float`

**能力**：无（纯函数）。

**做什么**：顺序求和再除以个数；空数组是 0.0。

**例子**：

```text
floatarray_mean(floatarray_from_list([1.0, 2.0, 3.0])) => 2.0
```

## floatarray_bytes_view

**签名**：`floatarray_bytes_view(xs: FloatArray) -> Bytes`

**能力**：无（纯函数）。

**做什么**：元素区的字节视图：一个 double 占 8 字节。

**例子的静态类型**：`Int`

**例子**：

```text
len(floatarray_bytes_view(floatarray_from_list([1.0, 2.0]))) => 16
```

## regex_match

**签名**：`regex_match(pattern: Text, text: Text) -> Result<Bool, RegexError>`

**能力**：无（纯函数）。

**做什么**：整串匹配：整段文本都要被 pattern 吃掉；加了 `^`/`$` 也只是同一件事。引擎自带（Thompson 构造 + Pike VM），最坏 O(n·m)，没有 ReDoS。

**例子**：

```text
regex_match("a[0-9]+", "a42") => Ok(true)
regex_match("a[0-9]+", "a42!") => Ok(false)
regex_match("(", "x") => Err(RegexError.InvalidPattern("(", 0))
```

## regex_find

**签名**：`regex_find(pattern: Text, text: Text) -> Result<Option<RegexMatch>, RegexError>`

**能力**：无（纯函数）。

**做什么**：找第一处匹配；下标按码点，`groups` 是捕获组 1..n 的文本，没参与的组是空串。

**例子**：

```text
regex_find("([a-z]+)-([0-9]+)", "id: ab-12") => Ok(Some(RegexMatch.RegexMatch(4, 9, ["ab", "12"])))
regex_find("[0-9]+", "abc") => Ok(None)
regex_find("a**", "aaa") => Err(RegexError.InvalidPattern("a**", 2))
```

## regex_replace

**签名**：`regex_replace(pattern: Text, text: Text, to: Text) -> Result<Text, RegexError>`

**能力**：无（纯函数）。

**做什么**：替换所有不重叠的匹配；`$0`–`$9` 取捕获组，`$$` 是字面 `$`。

**例子**：

```text
regex_replace("(\\w+)@(\\w+)", "bob@a", "$2:$1") => Ok("a:bob")
regex_replace("[0-9]+", "a1b22", "<$0>") => Ok("a<1>b<22>")
regex_replace("(", "x", "y") => Err(RegexError.InvalidPattern("(", 0))
```

## json_decode

**签名**：`json_decode::<T>(text: Text) -> Result<T, JsonDecodeError>`

**能力**：无（纯函数）。

**做什么**：把 JSON 文本解成 `derive Json` 的具名枚举。变体键、字段名与字段类型都要严格匹配；失败是 `Err(JsonDecodeError.…)`，不是陷阱。示例假定 `enum Point derive Json` 且字段为 `x`、`y`。

**例子的静态类型**：`Result<Point, JsonDecodeError>`

**例子**：

```text
json_decode::<Point>("\{ \"Make\": \{ \"x\": 1, \"y\": 2 \} \}") => Ok(Point.Make(1, 2))
```

## http_serve

**签名**：`http_serve(net: Net, host: Text, port: Int, max_requests: Int, handler: Fn<HttpRequest> -> HttpReply) -> Result<Int, NetError>`

**能力**：`Net`。以参数 `net: Net` 传入，调用方决定用真实环境还是 `fake_net()`。

**做什么**：运行HTTP/1.1服务；普通thesis handler接收HttpRequest并返回HttpReply，正文为Bytes、重复头保持列表。正请求上限达到后关闭监听并等待在途响应及子任务；0持续服务。假Net必须给正上限并走同一parser和handler。

**例子**：

```text
http_serve(net, "127.0.0.1", 0, 1, |request: HttpRequest| → HttpReply.HttpReply(200, [], text_bytes("ok"))) => Ok(1)
```

## gzip_compress

**签名**：`gzip_compress(data: Bytes, level: Int) -> Result<Bytes, CompressionError>`

**能力**：无（纯函数）。

**做什么**：以固定元数据生成 gzip；level 0..9。

**例子**：

```text
gzip_compress(text_bytes("abc"), 99) => Err(CompressionError.InvalidLevel)
```

## gzip_decompress

**签名**：`gzip_decompress(data: Bytes, max_output_bytes: Int) -> Result<Bytes, CompressionError>`

**能力**：无（纯函数）。

**做什么**：严格解压单个 gzip frame；限制实际输出，拒绝截断与尾随数据。

**例子**：

```text
gzip_decompress(text_bytes("bad"), 10) => Err(CompressionError.InvalidData)
```

## zstd_compress

**签名**：`zstd_compress(data: Bytes, level: Int) -> Result<Bytes, CompressionError>`

**能力**：无（纯函数）。

**做什么**：生成 Zstandard frame；level 1..22。

**例子**：

```text
zstd_compress(text_bytes("abc"), 99) => Err(CompressionError.InvalidLevel)
```

## zstd_decompress

**签名**：`zstd_decompress(data: Bytes, max_output_bytes: Int) -> Result<Bytes, CompressionError>`

**能力**：无（纯函数）。

**做什么**：严格解压单个 Zstandard frame；输出及窗口均有上限。

**例子**：

```text
zstd_decompress(text_bytes("bad"), 10) => Err(CompressionError.InvalidData)
```

## crypto_sha256

**签名**：`crypto_sha256(data: Bytes) -> Result<Bytes, CryptoError>`

**能力**：无（纯函数）。

**做什么**：计算 SHA-256，返回 32 字节摘要；不生成随机数。

**例子**：

```text
crypto_sha256(text_bytes("abc")) => Ok(b"\xba\x78\x16\xbf\x8f\x01\xcf\xea\x41\x41\x40\xde\x5d\xae\x22\x23\xb0\x03\x61\xa3\x96\x17\x7a\x9c\xb4\x10\xff\x61\xf2\x00\x15\xad")
```

## crypto_seal

**签名**：`crypto_seal(key: Bytes, nonce: Bytes, data: Bytes, aad: Bytes) -> Result<Bytes, CryptoError>`

**能力**：无（纯函数）。

**做什么**：XChaCha20-Poly1305 认证加密；密钥 32 字节、nonce 24 字节且同钥不可重复。

**例子**：

```text
crypto_seal(text_bytes(""), text_bytes(""), text_bytes(""), text_bytes("")) => Err(CryptoError.InvalidKey)
```

## crypto_open

**签名**：`crypto_open(key: Bytes, nonce: Bytes, data: Bytes, aad: Bytes) -> Result<Bytes, CryptoError>`

**能力**：无（纯函数）。

**做什么**：验证并解密；认证失败不返回明文。

**例子**：

```text
crypto_open(text_bytes("kkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkk"), text_bytes("nnnnnnnnnnnnnnnnnnnnnnnn"), text_bytes(""), text_bytes("")) => Err(CryptoError.Authentication)
```

## crypto_random_bytes

**签名**：`crypto_random_bytes(ffi: Foreign, length: Int) -> Result<Bytes, CryptoError>`

**能力**：`Foreign`。以参数 `ffi: Foreign` 传入，调用方决定用真实环境还是 `fake_foreign()`。

**做什么**：通过 OS 熵生成随机字节；需显式 Foreign 能力，最多 16 MiB。

**例子**：

```text
crypto_random_bytes(ffi, -1) => Err(CryptoError.ResourceLimit)
```

## crypto_password_hash

**签名**：`crypto_password_hash(ffi: Foreign, password: Bytes, ops: Int, memory_bytes: Int) -> Result<Text, CryptoError>`

**能力**：`Foreign`。以参数 `ffi: Foreign` 传入，调用方决定用真实环境还是 `fake_foreign()`。

**做什么**：Argon2id 带随机盐编码；需 Foreign，成本与内存有界。

**例子**：

```text
crypto_password_hash(ffi, text_bytes("pw"), 0, 8192) => Err(CryptoError.ResourceLimit)
```

## crypto_password_verify

**签名**：`crypto_password_verify(encoded: Text, password: Bytes, max_ops: Int, max_memory_bytes: Int) -> Result<Bool, CryptoError>`

**能力**：无（纯函数）。

**做什么**：验证 Argon2id；调用 provider 前检查编码成本，超过预算即拒绝。

**例子**：

```text
crypto_password_verify("bad", text_bytes("pw"), 2, 67108864) => Err(CryptoError.InvalidInput)
```

## http_serve_with_fs

**签名**：`http_serve_with_fs(net: Net, fs: Fs, host: Text, port: Int, max_requests: Int, handler: Fn<Fs, HttpRequest> -> HttpReply) -> Result<Int, NetError>`

**能力**：`Net, Fs`。以参数 `net: Net, fs: Fs` 传入，调用方决定用真实环境还是对应的假能力。

**做什么**：把文件能力作为handler的显式形参传入；服务返回前等待全部回调，闭包仍禁止捕获能力。真实Fs支持并发请求，假Fs采用单连接任务串行访问，假Net在同一解析路径中串行运行。

**例子**：

```text
http_serve_with_fs(net, fs, "127.0.0.1", 0, 1, |store: Fs, request: HttpRequest| → HttpReply.HttpReply(200, [], text_bytes("ok"))) => Ok(1)
```

## http_serve_tls

**签名**：`http_serve_tls(net: Net, certificate: Bytes, key: Bytes, host: Text, port: Int, max_requests: Int, handler: Fn<HttpRequest> -> HttpReply) -> Result<Int, TlsServeError>`

**能力**：`Net`。以参数 `net: Net` 传入，调用方决定用真实环境还是 `fake_net()`。

**做什么**：使用显式PEM证书和私钥提供TLS HTTP/1.1服务；凭据上限各1MiB，非法配置在监听前返回Configuration。复用普通HTTP的任务、限额、取消和回调生命周期；正常连接收尾在1秒内尝试发送close_notify。TlsServeError包括ListenFailed、Configuration、AcceptFailed和Cancelled。

**例子**：

```text
http_serve_tls(net, text_bytes("invalid"), text_bytes("invalid"), "127.0.0.1", 0, 1, |request: HttpRequest| → HttpReply.HttpReply(200, [], text_bytes("ok"))) => Err(TlsServeError.Configuration)
```

## http_serve_tls_with_fs

**签名**：`http_serve_tls_with_fs(net: Net, fs: Fs, certificate: Bytes, key: Bytes, host: Text, port: Int, max_requests: Int, handler: Fn<Fs, HttpRequest> -> HttpReply) -> Result<Int, TlsServeError>`

**能力**：`Net, Fs`。以参数 `net: Net, fs: Fs` 传入，调用方决定用真实环境还是对应的假能力。

**做什么**：TLS服务显式把Fs传给handler，保持能力边界；证书和私钥仍由调用方传入Bytes，若从文件读取则由调用方使用Fs。假Fs采用单连接任务串行访问。

**例子**：

```text
http_serve_tls_with_fs(net, fs, text_bytes("invalid"), text_bytes("invalid"), "127.0.0.1", 0, 1, |store: Fs, request: HttpRequest| → HttpReply.HttpReply(200, [], text_bytes("ok"))) => Err(TlsServeError.Configuration)
```

## float_sqrt

**签名**：`float_sqrt(value: Float) -> Float`

**能力**：无（纯函数）。

**做什么**：平方根。负数给 NaN（IEEE）。

**例子**：

```text
float_sqrt(9.0) => 3.0
```

## float_sin

**签名**：`float_sin(value: Float) -> Float`

**能力**：无（纯函数）。

**做什么**：正弦，参数是弧度。

**例子**：

```text
float_sin(0.0) => 0.0
```

## float_cos

**签名**：`float_cos(value: Float) -> Float`

**能力**：无（纯函数）。

**做什么**：余弦，参数是弧度。

**例子**：

```text
float_cos(0.0) => 1.0
```

## float_tan

**签名**：`float_tan(value: Float) -> Float`

**能力**：无（纯函数）。

**做什么**：正切，参数是弧度。

**例子**：

```text
float_tan(0.0) => 0.0
```

## float_log

**签名**：`float_log(value: Float) -> Float`

**能力**：无（纯函数）。

**做什么**：自然对数。非正数给 NaN 或负无穷（IEEE）。

**例子**：

```text
float_log(1.0) => 0.0
```

## float_exp

**签名**：`float_exp(value: Float) -> Float`

**能力**：无（纯函数）。

**做什么**：e 的幂。

**例子**：

```text
float_exp(0.0) => 1.0
```

## float_floor

**签名**：`float_floor(value: Float) -> Float`

**能力**：无（纯函数）。

**做什么**：向下取整，结果仍是 Float（要整数就显式 int_from_float）。

**例子**：

```text
float_floor(2.7) => 2.0
```

## float_ceil

**签名**：`float_ceil(value: Float) -> Float`

**能力**：无（纯函数）。

**做什么**：向上取整，结果仍是 Float。

**例子**：

```text
float_ceil(2.1) => 3.0
```

## float_round

**签名**：`float_round(value: Float) -> Float`

**能力**：无（纯函数）。

**做什么**：四舍五入到最近的整数（.5 远离零），结果仍是 Float。

**例子**：

```text
float_round(2.5) => 3.0
```

## float_abs

**签名**：`float_abs(value: Float) -> Float`

**能力**：无（纯函数）。

**做什么**：绝对值。

**例子**：

```text
float_abs(-2.5) => 2.5
```

## float_pow

**签名**：`float_pow(base: Float, exponent: Float) -> Float`

**能力**：无（纯函数）。

**做什么**：幂运算。

**例子**：

```text
float_pow(2.0, 10.0) => 1024.0
```

## 不收录的名字

下面这些名字编译器也认识，但**不是**给用户调用的标准库函数。排除表在 `builtins.json` 里，覆盖门要求每个名字要么有正文、要么在这里有理由。

| 名字 | 理由 |
| --- | --- |
| `Ok` | 语言级 Result 构造器，不是标准库函数；语法在 LANGUAGE.md §3.5 与教程里讲。 |
| `Err` | 语言级 Result 构造器，不是标准库函数；语法在 LANGUAGE.md §3.5 与教程里讲。 |
| `Some` | 语言级 Option 构造器，不是标准库函数；语法在 LANGUAGE.md §3.5 与教程里讲。 |
| `None` | 语言级 Option 空值，不是标准库函数；语法在 LANGUAGE.md §3.5 与教程里讲。 |
| `none` | None 的小写拼法，同一个语言级构造器，不重复收一条。 |
| `fake_console` | 假能力构造器：只用于 example 的输入，不是用户可以依赖的运行期 API；教程 §4 讲用法。 |
| `fake_console_input` | 假能力构造器：只用于 example 的输入，预置 read_line 的返回行。 |
| `fake_fs` | 假能力构造器：只用于 example 的输入（空文件系统）。 |
| `fake_fs_file` | 假能力构造器：只用于 example 的输入，预置一个文件。 |
| `fake_fs_bytes` | 假能力构造器（测试用），不是标准库函数：往假 Fs 里放任意字节，用来构造 Text 装不下的内容（例如非法 UTF-8）。 |
| `fake_env` | 假能力构造器：只用于 example 的输入（空环境）。 |
| `fake_env_var` | 假能力构造器：只用于 example 的输入，预置一条环境变量。 |
| `fake_clock` | 假能力构造器：只用于 example 的输入，给一个固定时刻。 |
| `fake_foreign` | 假能力构造器：只用于 extern fn 的 example 输入（4.1）。 |
| `fake_process` | 假能力构造器：只用于 example 的输入（一律拒绝执行）。 |
| `fake_process_result` | 假能力构造器：只用于 example 的输入，预置一条命令结果。 |
| `replay_fs` | 录制重放构造器：参数是磁盘上的磁带文件，不能像 fake_* 那样合成输入；格式与用法在 specs/record-replay-design.md 讲。 |
| `replay_console` | 录制重放构造器：参数是磁盘上的磁带文件，不能像 fake_* 那样合成输入；格式与用法在 specs/record-replay-design.md 讲。 |
| `fake_net` | 假能力构造器：只用于 example 的输入（脚本化的假网络，specs/net-design.md §4）。 |
| `fake_net_incoming` | 假能力构造器：只用于 example 的输入，往假网络里排一条进来的连接。 |
| `fake_net_listener` | 假能力构造器：只用于 example 的输入，造一个假监听句柄（记住给定的端口）。 |
| `fake_net_connection` | 假能力构造器：只用于 example 的输入，造一条带待读字节的假连接。 |
| `fake_net_response` | 假能力构造器：只用于 example 的输入，给假网络预置「这个 URL 回这个响应」（客户端方向；`http_get` / `http_post` 的命中路径就是它）。 |
| `join` | 语言级并发原语（6.1），不是标准库函数；`join(t)` 借任务句柄、返回被 spawn 调用的结果，规则见 specs/concurrency-syntax-design.md §1.3。 |
| `join_until` | 语言级并发原语（6.1 设计、并发 B 期切片落地），不是标准库函数；`join_until(t, clock, 绝对毫秒时刻)` 返回 `Option<T>`，规则与已知边界见 specs/concurrency-syntax-design.md §1.2 与 specs/verifications/CONCURRENCY-B.md。 |
| `channel` | 语言级并发原语（并发 B 期切片）：`channel::<T>(容量)` 创建一个有界通道；返回资源句柄，`example` 的单表达式探针合成不了「创建 + 发送 + 接收」这种语句序列，规则见 specs/concurrency-syntax-design.md 规则七。 |
| `send` | 语言级并发原语（并发 B 期切片）：`send(通道, 值) -> Bool` 在通道满时阻塞；探针合成不了一个阻塞式调用的上下文，规则见 specs/concurrency-syntax-design.md 规则八。 |
| `recv` | 语言级并发原语（并发 B 期切片）：`recv(通道) -> Option<T>` 在通道空时阻塞；探针合成不了一个阻塞式调用的上下文，规则见 specs/concurrency-syntax-design.md 规则八。 |
| `close` | 语言级并发原语（并发 B 期切片）：`close(通道) -> Unit` 返回 Unit，不是可以放进 example 尾表达式的值；规则见 specs/concurrency-syntax-design.md 规则九。 |
| `i8_from_int` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `int_from_i8` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `u8_from_int` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `int_from_u8` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `i32_from_int` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `int_from_i32` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `u32_from_int` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `int_from_u32` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `i64_from_int` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `int_from_i64` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `u64_from_int` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `int_from_u64` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `f32_from_float` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
| `float_from_f32` | 定宽类型的转换。需要一个定宽字面量才能写 example，而语言里没有这种字面量（只能从 `Int` / `Float` 显式转过来，且收窄是 `Option`）。用法见 LANGUAGE.md §3.5.14 与 examples/sized.ths |
