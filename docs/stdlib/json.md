<!-- 由 tools/gen_stdlib_docs.py 生成：examples/json.ths 的 intent 与 example。不要手改。 -->

# json

edition 2027

## enum Json

Null, Boolean(Bool), Number(Float), String(Text), Array(List<Json>), Object(Map<Text, Json>)

## enum JsonError

UnexpectedEnd, UnexpectedChar(Int, Text), BadNumber(Int), BadEscape(Int), TooDeep(Int)

## enum Step

At(Json, Int)

const MaxDepth

## fn byte_at(src: Bytes, at: Int) -> Int

取一个字节；越界给 -1。只在库内部用，公开的 API 里没有哨兵。

```text
example byte_at(text_bytes("A"), 0) => 65
example byte_at(text_bytes("A"), 7) => (-1)
```

## fn is_space(b: Int) -> Bool

JSON 的空白只有四个：空格、制表、回车、换行。

```text
example is_space(32) => true
example is_space(10) => true
example is_space(65) => false
```

## fn is_digit(b: Int) -> Bool

ASCII 数字。

```text
example is_digit(48) => true
example is_digit(57) => true
example is_digit(47) => false
```

## fn is_hex(b: Int) -> Bool

十六进制数字，大小写都算。

```text
example is_hex(48) => true
example is_hex(102) => true
example is_hex(71) => false
```

## fn hex_value(b: Int) -> Int

一位十六进制的值；不是十六进制给 -1。

```text
example hex_value(48) => 0
example hex_value(102) => 15
example hex_value(71) => (-1)
```

## fn skip_space(src: Bytes, at: Int) -> Int

跳过空白，返回第一个非空白字节的下标。

```text
example skip_space(text_bytes("  x"), 0) => 2
example skip_space(text_bytes("   "), 0) => 3
example skip_space(text_bytes(""), 0) => 0
```

## fn char_text(src: Bytes, at: Int) -> Text

把出错位置的那个字节渲染成一个字符，给诊断用；越界或非法字节给问号。

```text
example char_text(text_bytes("x"), 0) => "x"
example char_text(text_bytes("x"), 9) => "?"
```

## fn text_range(src: Bytes, from: Int, to: Int) -> Result<Text, JsonError>

把一段字节解成文本；不是合法 UTF-8 就是 BadEscape。

```text
example text_range(text_bytes("ab"), 0, 2) => Ok("ab")
example text_range(text_bytes("ab"), 0, 9) => Ok("ab")
```

## fn json_parse(source: Text) -> Result<Json, JsonError>

解析一段 JSON 文本；值之后只允许空白。

```text
example json_parse("null") => Ok(Json.Null)
example json_parse(" true ") => Ok(Json.Boolean(true))
example json_parse("1") => Ok(Json.Number(1.0))
example json_parse("\"hi\"") => Ok(Json.String("hi"))
example json_parse("[1,2]") => Ok(Json.Array([Json.Number(1.0), Json.Number(2.0)]))
example json_parse("{}") => Ok(Json.Object(map_new()))
example json_parse("") => Err(JsonError.UnexpectedEnd)
example json_parse("1 2") => Err(JsonError.UnexpectedChar(2, "2"))
```

## fn parse_top(src: Bytes) -> Result<Json, JsonError>

解析一个值，然后要求后面只剩空白。

```text
example parse_top(text_bytes(" 1 ")) => Ok(Json.Number(1.0))
example parse_top(text_bytes("1 x")) => Err(JsonError.UnexpectedChar(2, "x"))
```

## fn finish_top(src: Bytes, at: Int, value: Json) -> Result<Json, JsonError>

值之后只能是文件尾。

```text
example finish_top(text_bytes(""), 0, Json.Null) => Ok(Json.Null)
example finish_top(text_bytes("x"), 0, Json.Null) => Err(JsonError.UnexpectedChar(0, "x"))
```

## fn parse_value(src: Bytes, at: Int, depth: Int) -> Result<Step, JsonError>

从 at 开始解析一个值；太深先被深度上限拦住。

```text
example parse_value(text_bytes("null"), 0, 0) => Ok(Step.At(Json.Null, 4))
example parse_value(text_bytes("[1]"), 0, 0) => Ok(Step.At(Json.Array([Json.Number(1.0)]), 3))
example parse_value(text_bytes("null"), 0, 5000) => Err(JsonError.TooDeep(1000))
```

## fn begin_value(src: Bytes, at: Int, depth: Int) -> Result<Step, JsonError>

看首字节决定是哪种值。

```text
example begin_value(text_bytes("true"), 0, 0) => Ok(Step.At(Json.Boolean(true), 4))
example begin_value(text_bytes(""), 0, 0) => Err(JsonError.UnexpectedEnd)
```

## fn literal_end(src: Bytes, at: Int, word: Text) -> Int

整词字面量的结束位置；词不匹配给 -1。

```text
example literal_end(text_bytes("true"), 0, "true") => 4
example literal_end(text_bytes("tru"), 0, "true") => (-1)
```

## fn parse_literal(src: Bytes, at: Int, word: Text, value: Json) -> Result<Step, JsonError>

true / false / null：整词比对，不许截断（`tru` 不算 true）。

```text
example parse_literal(text_bytes("true"), 0, "true", Json.Boolean(true)) => Ok(Step.At(Json.Boolean(true), 4))
example parse_literal(text_bytes("tru"), 0, "true", Json.Boolean(true)) => Err(JsonError.UnexpectedChar(0, "t"))
```

## fn number_int_end(src: Bytes, at: Int) -> Int

整数部分之后的第一个下标。

```text
example number_int_end(text_bytes("12"), 0) => 2
example number_int_end(text_bytes("-7"), 0) => 2
example number_int_end(text_bytes("-"), 0) => 1
```

## fn digits_end(src: Bytes, at: Int) -> Int

从 at 开始连续数字的结束位置。

```text
example digits_end(text_bytes("25x"), 0) => 2
example digits_end(text_bytes("x"), 0) => 0
```

## fn leading_zero(src: Bytes, at: Int) -> Bool

JSON 数字不允许前导零：`01`、`-01` 都非法，单独的 `0` 合法。

```text
example leading_zero(text_bytes("01"), 0) => true
example leading_zero(text_bytes("0"), 0) => false
example leading_zero(text_bytes("0.5"), 0) => false
```

## fn parse_number(src: Bytes, at: Int) -> Result<Step, JsonError>

解析一个 JSON 数字：可选负号、整数、可选小数、可选指数。

```text
example parse_number(text_bytes("1"), 0) => Ok(Step.At(Json.Number(1.0), 1))
example parse_number(text_bytes("-2.5e3"), 0) => Ok(Step.At(Json.Number((-2500.0)), 6))
example parse_number(text_bytes("1."), 0) => Err(JsonError.BadNumber(0))
example parse_number(text_bytes("1e"), 0) => Err(JsonError.BadNumber(0))
example parse_number(text_bytes("-"), 0) => Err(JsonError.BadNumber(0))
```

## fn number_fraction(src: Bytes, at: Int, start: Int) -> Result<Step, JsonError>

可选的小数部分；有小数点就必须至少一位数字。

```text
example number_fraction(text_bytes("1"), 1, 0) => Ok(Step.At(Json.Number(1.0), 1))
example number_fraction(text_bytes("1."), 1, 0) => Err(JsonError.BadNumber(0))
```

## fn number_exponent(src: Bytes, at: Int, start: Int) -> Result<Step, JsonError>

可选的指数部分；有 `e` 就必须至少一位数字。

```text
example number_exponent(text_bytes("1"), 1, 0) => Ok(Step.At(Json.Number(1.0), 1))
example number_exponent(text_bytes("1e"), 1, 0) => Err(JsonError.BadNumber(0))
```

## fn number_build(src: Bytes, start: Int, end: Int) -> Result<Step, JsonError>

把扫描到的数字文本转成 Float；转不了是 BadNumber。

```text
example number_build(text_bytes("1"), 0, 1) => Ok(Step.At(Json.Number(1.0), 1))
example number_build(text_bytes("x"), 0, 1) => Err(JsonError.BadNumber(0))
```

## fn string_end(src: Bytes, at: Int) -> Int

找闭引号，跳过被反斜杠转义的引号；没找到给 -1。

```text
example string_end(text_bytes("a\""), 0) => 1
example string_end(text_bytes("abc"), 0) => (-1)
```

## fn next_backslash(src: Bytes, at: Int, to: Int) -> Int

找下一个反斜杠；没有给 -1。这是让转义解析保持线性的那个循环。

```text
example next_backslash(text_bytes("ab\\n"), 0, 4) => 2
example next_backslash(text_bytes("ab"), 0, 2) => (-1)
```

## fn parse_string(src: Bytes, at: Int) -> Result<Step, JsonError>

解析一个字符串值；at 指向开引号。

```text
example parse_string(text_bytes("\"a\""), 0) => Ok(Step.At(Json.String("a"), 3))
example parse_string(text_bytes("\"a"), 0) => Err(JsonError.UnexpectedEnd)
example parse_string(text_bytes("\"a\\nb\""), 0) => Ok(Step.At(Json.String("a\nb"), 6))
```

## fn string_body(src: Bytes, from: Int, at: Int, to: Int, next: Int) -> Result<Step, JsonError>

把引号之间那段解出来，然后包成字符串值。

```text
example string_body(text_bytes("\"ab\""), 1, 1, 3, 4) => Ok(Step.At(Json.String("ab"), 4))
```

## fn unescape(src: Bytes, from: Int, at: Int, to: Int) -> Result<Text, JsonError>

普通段直达；遇到反斜杠就交给 escape_at，剩下的递归。

```text
example unescape(text_bytes("ab"), 0, 0, 2) => Ok("ab")
example unescape(text_bytes("a\\nb"), 0, 0, 4) => Ok("a\nb")
```

## fn escape_piece(kind: Int) -> Text

六种两字节转义各自的那个字符；`\uXXXX` 另有路径，用 0 表示「不是这些」。

```text
example escape_piece(110) => "\n"
example escape_piece(116) => "\t"
example escape_piece(34) => "\""
example escape_piece(117) => ""
```

## fn cp_of_escape(kind: Int) -> Int

两字节转义的目标码点；不认识的给 -1。

```text
example cp_of_escape(110) => 10
example cp_of_escape(116) => 9
example cp_of_escape(117) => (-1)
```

## fn escape_at(src: Bytes, from: Int, at: Int, to: Int) -> Result<Text, JsonError>

解一个转义：两字节的六种走一条路，`\uXXXX` 走另一条。

```text
example escape_at(text_bytes("a\\nb"), 0, 1, 4) => Ok("a\nb")
example escape_at(text_bytes("a\\qb"), 0, 1, 4) => Err(JsonError.BadEscape(1))
```

## fn escape_tail(src: Bytes, from: Int, at: Int, width: Int, piece: Text, to: Int) -> Result<Text, JsonError>

普通段 + 这一段转义出来的字符 + 剩下的递归。

```text
example escape_tail(text_bytes("a\\nb"), 0, 1, 2, "\n", 4) => Ok("a\nb")
```

## fn hex4(src: Bytes, at: Int) -> Int

四位十六进制的值；越界或非十六进制给 -1。

```text
example hex4(text_bytes("0041"), 0) => 65
example hex4(text_bytes("ZZZZ"), 0) => (-1)
example hex4(text_bytes("00"), 0) => (-1)
```

## fn unicode_tail(src: Bytes, from: Int, at: Int, to: Int) -> Result<Text, JsonError>

解 `\uXXXX`；合法码点走 escape_tail，非法是 BadEscape。

```text
example unicode_tail(text_bytes("\\u0041"), 0, 0, 6) => Ok("A")
example unicode_tail(text_bytes("\\uD800"), 0, 0, 6) => Err(JsonError.BadEscape(0))
```

## fn parse_array(src: Bytes, at: Int, depth: Int) -> Result<Step, JsonError>

解析数组；at 指向开方括号。

```text
example parse_array(text_bytes("[]"), 0, 0) => Ok(Step.At(Json.Array([]), 2))
example parse_array(text_bytes("[1,2]"), 0, 0) => Ok(Step.At(Json.Array([Json.Number(1.0), Json.Number(2.0)]), 5))
example parse_array(text_bytes("[1,]"), 0, 0) => Err(JsonError.UnexpectedChar(3, "]"))
```

## fn array_items(src: Bytes, at: Int, depth: Int, acc: List<Json>) -> Result<Step, JsonError>

解析数组的一个元素，再交给 array_separator（带着已经收下的 acc）。

```text
example array_items(text_bytes("1"), 0, 0, []) => Err(JsonError.UnexpectedEnd)
```

## fn array_separator(src: Bytes, at: Int, depth: Int, value: Json, acc: List<Json>) -> Result<Step, JsonError>

元素之后：逗号继续，闭方括号收尾。

```text
example array_separator(text_bytes("]"), 0, 0, Json.Null, []) => Ok(Step.At(Json.Array([Json.Null]), 1))
example array_separator(text_bytes(",1]"), 0, 0, Json.Null, []) => Ok(Step.At(Json.Array([Json.Null, Json.Number(1.0)]), 3))
```

## fn parse_object(src: Bytes, at: Int, depth: Int) -> Result<Step, JsonError>

解析对象；at 指向开花括号。

## fn object_member(src: Bytes, at: Int, depth: Int, fields: Map<Text, Json>) -> Result<Step, JsonError>

对象的键必须带引号。

```text
example object_member(text_bytes("x"), 0, 0, map_new()) => Err(JsonError.UnexpectedChar(0, "x"))
```

## fn object_has_a(source: Text) -> Bool

解析一个对象之后，里面确实有成员 a。

```text
example object_has_a("{\"a\":1}") => true
example object_has_a("{}") => false
```

## fn object_key_text(src: Bytes, at: Int, depth: Int, fields: Map<Text, Json>, keyValue: Json) -> Result<Step, JsonError>

键解析出来的是一段 Json（字符串变体），这里把它的文本取出来。

```text
example object_key_text(text_bytes(""), 0, 0, map_new(), Json.String("k")) => Err(JsonError.UnexpectedEnd)
```

## fn object_colon(src: Bytes, at: Int, depth: Int, fields: Map<Text, Json>, key: Text) -> Result<Step, JsonError>

键之后必须是冒号。

```text
example object_colon(text_bytes(":"), 0, 0, map_new(), "k") => Err(JsonError.UnexpectedEnd)
example object_colon(text_bytes("x"), 0, 0, map_new(), "k") => Err(JsonError.UnexpectedChar(0, "x"))
```

## fn object_value(src: Bytes, at: Int, depth: Int, fields: Map<Text, Json>, key: Text) -> Result<Step, JsonError>

冒号之后是一个值。

```text
example object_value(text_bytes(""), 0, 0, map_new(), "k") => Err(JsonError.UnexpectedEnd)
```

## fn object_separator(src: Bytes, at: Int, depth: Int, fields: Map<Text, Json>, key: Text, value: Json) -> Result<Step, JsonError>

成员之后：逗号继续，闭花括号收尾。

```text
example object_separator(text_bytes("x"), 0, 0, map_new(), "k", Json.Null) => Err(JsonError.UnexpectedChar(0, "x"))
```

## fn json_text(value: Json) -> Text

把一个 Json 值打印成 JSON 文本。

```text
example json_text(Json.Null) => "null"
example json_text(Json.Boolean(false)) => "false"
example json_text(Json.Number(1.5)) => "1.5"
example json_text(Json.String("hi")) => "\"hi\""
example json_text(Json.Array([Json.Null, Json.Number(2.0)])) => "[null,2]"
```

## fn render(value: Json) -> Text

按变体分派。

```text
example render(Json.Null) => "null"
example render(Json.String("a")) => "\"a\""
```

## fn quoted(value: Text) -> Text

加引号并转义反斜杠与引号；换行、制表、回车写成两字节转义。

```text
example quoted("") => "\"\""
example quoted("hi") => "\"hi\""
example quoted("a\"b") => "\"a\\\"b\""
```

## fn render_array(items: List<Json>, at: Int, out: Text) -> Text

逐项打印，逗号分隔。累加走 `out = out + …`，所以是摊销线性的。

```text
example render_array([], 0, "[") => "[]"
example render_array([Json.Null], 0, "[") => "[null]"
```

## fn render_object(keys: List<Text>, fields: Map<Text, Json>, at: Int, out: Text) -> Text

按键的插入顺序打印成员。

```text
example render_object([], map_new(), 0, "{") => "{}"
example render_object([], map_new(), 0, "") => "}"
```

## fn round_trip(source: Text) -> Bool

解析再打印，必须等价：`json_parse(json_text(v)) == Ok(v)` 的文本侧。

```text
example round_trip("null") => true
example round_trip("true") => true
example round_trip("1") => true
example round_trip("-2.5") => true
example round_trip("\"hi\"") => true
example round_trip("[1,2]") => true
example round_trip("{\"a\":1}") => true
```

## fn deep_array(levels: Int) -> Text

造一段 levels 层嵌套的数组文本。

```text
example deep_array(0) => ""
example deep_array(2) => "[["
```

## fn too_deep(levels: Int) -> Bool

嵌套一千层以上必须是 TooDeep，而不是栈溢出。

```text
example too_deep(1500) => true
example too_deep(10) => false
```

## fn rejects(source: Text) -> Bool

必须拒绝的写法各一条。

```text
example rejects("[1,]") => true
example rejects("{\"a\":}") => true
example rejects("0777") => true
example rejects("01") => true
example rejects("1.") => true
example rejects("\"a") => true
example rejects("\"\\q\"") => true
example rejects("tru") => true
example rejects("nul") => true
example rejects("[") => true
```

## fn accepts(source: Text) -> Bool

必须接受的写法各一条。

```text
example accepts("null") => true
example accepts("[true,false,null]") => true
example accepts("{\"a\":[1,2.5e-3,\"x\"]}") => true
example accepts("\"\\u0041\\u00e9\"") => true
example accepts("\"a\\tb\\n\"") => true
example accepts("\"\\uD83D\\uDE00\"") => false
example accepts("  [ ]  ") => true
```

## fn main(out: Console) -> Unit

跑一遍 JSON，看实际输出。

## enum TextError

InvalidUtf8(Int)
