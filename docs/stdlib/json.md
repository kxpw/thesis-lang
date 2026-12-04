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
example text_range(text_bytes("é"), 1, 2) => Err(JsonError.BadEscape(1))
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

## fn parse_literal(src: Bytes, at: Int, first: Int) -> Result<Step, JsonError>

首字节已匹配；直接比较 true / false / null 的 ASCII 后缀，不创建临时文本。

```text
example parse_literal(text_bytes("true"), 0, 116) => Ok(Step.At(Json.Boolean(true), 4))
example parse_literal(text_bytes("tru"), 0, 116) => Err(JsonError.UnexpectedChar(0, "t"))
example parse_literal(text_bytes(" false"), 1, 102) => Ok(Step.At(Json.Boolean(false), 6))
example parse_literal(text_bytes("nulé"), 0, 110) => Err(JsonError.UnexpectedChar(0, "n"))
```

## fn parse_number(src: Bytes, at: Int) -> Result<Step, JsonError>

解析一个 JSON 数字；扫描整数和小数的同时累计短数字。

```text
example parse_number(text_bytes("1"), 0) => Ok(Step.At(Json.Number(1.0), 1))
example parse_number(text_bytes("0.1"), 0) => Ok(Step.At(Json.Number(0.1), 3))
example parse_number(text_bytes("0.1234567890123]"), 0) => Ok(Step.At(Json.Number(0.1234567890123), 15))
example parse_number(text_bytes("-0.1234567890123]"), 0) => Ok(Step.At(Json.Number((-0.1234567890123)), 16))
example parse_number(text_bytes("999999999999999"), 0) => Ok(Step.At(Json.Number(9.99999999999999e+14), 15))
example parse_number(text_bytes("9007199254740993"), 0) => Ok(Step.At(Json.Number(9.007199254740992e+15), 16))
example parse_number(text_bytes("0.00000000000000000000000000000000001"), 0) => Ok(Step.At(Json.Number(1.0e-35), 37))
example parse_number(text_bytes("123456789012345678901234567890,"), 0) => Ok(Step.At(Json.Number(1.2345678901234568e+29), 30))
example parse_number(text_bytes("-2.5e3"), 0) => Ok(Step.At(Json.Number((-2500.0)), 6))
example parse_number(text_bytes("12E+002,"), 0) => Ok(Step.At(Json.Number(1200.0), 7))
example parse_number(text_bytes("1e-300"), 0) => Ok(Step.At(Json.Number(1.0e-300), 6))
example parse_number(text_bytes("1e999"), 0) => Err(JsonError.BadNumber(0))
example parse_number(text_bytes("1e-999"), 0) => Err(JsonError.BadNumber(0))
example parse_number(text_bytes("-"), 0) => Err(JsonError.BadNumber(0))
example parse_number(text_bytes("-.5"), 0) => Ok(Step.At(Json.Number((-0.5)), 3))
example parse_number(text_bytes("-inf"), 0) => Err(JsonError.BadNumber(0))
example parse_number(text_bytes("1."), 0) => Err(JsonError.BadNumber(0))
example parse_number(text_bytes("1e"), 0) => Err(JsonError.BadNumber(0))
example parse_number(text_bytes("中01"), 3) => Err(JsonError.BadNumber(3))
example parse_number(text_bytes("中-01"), 3) => Err(JsonError.BadNumber(3))
example parse_number(text_bytes("中1E+"), 3) => Err(JsonError.BadNumber(3))
example parse_number(text_bytes("中1-2"), 3) => Err(JsonError.BadNumber(3))
example parse_number(text_bytes("中-1.25]"), 3) => Ok(Step.At(Json.Number((-1.25)), 8))
```

## fn number_exponent(src: Bytes, at: Int, start: Int) -> Result<Step, JsonError>

指数的可选正负号和至少一位数字；验证后交给 Float 解析器。

## fn short_number(digits: Int, divisor: Int, negative: Bool, end: Int) -> Result<Step, JsonError>

用一次除法将两个可精确表示的整数转换为 Float；最后取负，保留负零。

## fn number_spelling(source: Text) -> Text

检查 Float 的打印形式，让测试能区分正零和负零。

```text
example number_spelling("0") => "0"
example number_spelling("-0") => "-0"
example number_spelling("-0.0") => "-0"
example number_spelling("-0.00000000000000000000") => "-0"
example number_spelling("-0e+10") => "-0"
```

## fn number_fallback(src: Bytes, start: Int, end: Int) -> Result<Step, JsonError>

Use the full Float parser for exponents, long literals, and other spellings.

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
example parse_string(text_bytes("\"你好\""), 0) => Ok(Step.At(Json.String("你好"), 8))
example parse_string(text_bytes("\"a\\q\""), 0) => Err(JsonError.BadEscape(2))
example parse_string(text_bytes("\"a\\q"), 0) => Err(JsonError.UnexpectedEnd)
example parse_string(text_bytes("\"中\\n\\t\\u00e9😀\""), 0) => Ok(Step.At(Json.String("中\n\té😀"), 19))
example parse_string(text_bytes("\"\\\\\\\"\\/\""), 0) => Ok(Step.At(Json.String("\\\"/"), 8))
example parse_string(text_bytes("\"中\\n\\q\""), 0) => Err(JsonError.BadEscape(6))
example parse_string(text_bytes("\"\\u12\""), 0) => Err(JsonError.BadEscape(1))
example parse_string(text_bytes("\"\\u12"), 0) => Err(JsonError.UnexpectedEnd)
example parse_string(text_bytes("\"\\n\\uD83D\\uDE00\""), 0) => Err(JsonError.BadEscape(3))
```

## fn string_special(src: Bytes, at: Int) -> Int

Scan until the first quote, backslash, or end of input.

## fn string_after_escape(src: Bytes, from: Int, first: Int) -> Result<Step, JsonError>

Locate the closing quote after the first escape and decode starting at that escape.

## fn decode_string(src: Bytes, from: Int, first: Int, close: Int) -> Result<Text, JsonError>

顺序追加普通段和转义字符，避免递归拼接不断变长的尾部。

```text
example decode_string(text_bytes("中\\q\""), 1, 3, 5) => Err(JsonError.BadEscape(3))
example decode_string(text_bytes("中\\n\""), 1, 3, 5) => Err(JsonError.BadEscape(1))
```

## fn finish_decoded_string(src: Bytes, start: Int, close: Int, out: Text) -> Result<Text, JsonError>

追加闭引号之前的最后一段普通文本。

## fn escaped_chunk(src: Bytes, from: Int, at: Int, kind: Int, close: Int) -> Result<Text, JsonError>

先检查当前转义，再检查它前面的普通段，保留错误优先级。

## fn prepend_escape_prefix(src: Bytes, from: Int, at: Int, piece: Text) -> Result<Text, JsonError>

连续转义之间没有普通文本时，不创建空字节切片。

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

## fn escaped_piece(src: Bytes, at: Int, kind: Int, close: Int) -> Result<Text, JsonError>

解一个转义；失败时报告反斜杠的字节位置。

```text
example escaped_piece(text_bytes("\\q"), 0, 113, 2) => Err(JsonError.BadEscape(0))
```

## fn simple_escape(at: Int, piece: Text) -> Result<Text, JsonError>

两字节转义的结果非空；空文本用来标记非法转义。

## fn hex4(src: Bytes, at: Int) -> Int

四位十六进制的值；越界或非十六进制给 -1。

```text
example hex4(text_bytes("0041"), 0) => 65
example hex4(text_bytes("ZZZZ"), 0) => (-1)
example hex4(text_bytes("00"), 0) => (-1)
```

## fn unicode_piece(src: Bytes, at: Int, close: Int) -> Result<Text, JsonError>

解 `\uXXXX`；坏十六进制或代理码点仍是 BadEscape。

```text
example unicode_piece(text_bytes("\\u0041"), 0, 6) => Ok("A")
example unicode_piece(text_bytes("\\uD800"), 0, 6) => Err(JsonError.BadEscape(0))
```

## fn parse_array(src: Bytes, at: Int, depth: Int) -> Result<Step, JsonError>

解析数组；at 指向开方括号。

```text
example parse_array(text_bytes("[]"), 0, 0) => Ok(Step.At(Json.Array([]), 2))
example parse_array(text_bytes("[1,2]"), 0, 0) => Ok(Step.At(Json.Array([Json.Number(1.0), Json.Number(2.0)]), 5))
example parse_array(text_bytes("[1,]"), 0, 0) => Err(JsonError.UnexpectedChar(3, "]"))
example parse_array(text_bytes("[1, \t]"), 0, 0) => Err(JsonError.UnexpectedChar(5, "]"))
example parse_array(text_bytes("[ 1, \t2 ]"), 0, 0) => Ok(Step.At(Json.Array([Json.Number(1.0), Json.Number(2.0)]), 9))
```

## fn array_items(src: Bytes, at: Int, depth: Int, acc: List<Json>) -> Result<Step, JsonError>

解析数组的元素，循环到闭方括号。栈深只跟嵌套深度有关，跟元素个数无关。

```text
example array_items(text_bytes("1"), 0, 0, []) => Err(JsonError.UnexpectedEnd)
example array_items(text_bytes("[1,2]"), 1, 0, []) => Ok(Step.At(Json.Array([Json.Number(1.0), Json.Number(2.0)]), 5))
example array_items(text_bytes("[1]"), 1, 0, []) => Ok(Step.At(Json.Array([Json.Number(1.0)]), 3))
example array_items(text_bytes("[1"), 1, 0, []) => Err(JsonError.UnexpectedEnd)
example array_items(text_bytes("[1 x"), 1, 0, []) => Err(JsonError.UnexpectedChar(3, "x"))
```

## enum Loop

Loop(Int, List<Json>, Int, Result<Step, JsonError>)

## fn pending(elements: List<Json>, at: Int) -> Loop

还没开始：继续。

## fn advance(src: Bytes, state: Loop, depth: Int) -> Loop

读一个元素，再决定是继续、收尾还是失败。

## fn settle(src: Bytes, at: Int, elements: List<Json>, value: Json) -> Loop

元素之后：逗号继续、闭方括号收尾、别的失败。

## fn match_separator(src: Bytes, at: Int, kept: List<Json>, marker: Int) -> Loop

逗号、闭方括号、EOF、别的。

```text
example match_separator(text_bytes("]"), 0, [], 93) => Loop.Loop(1, [], 1, Ok(Step.At(Json.Array([]), 1)))
```

## fn is_final(state: Loop) -> Bool

收尾或失败就不再来一轮。

## fn result_of(state: Loop) -> Result<Step, JsonError>

循环结束后的结果。

## fn error_of(stepped: Result<Step, JsonError>) -> JsonError

错误原因；成功时给一个占位。

## fn value_of(stepped: Result<Step, JsonError>) -> Option<Json>

解析出来的值；失败给 None。

## fn next_of(stepped: Result<Step, JsonError>) -> Int

下一个下标；失败给 0。

## fn unwrap(found: Option<Json>) -> Json

已经判过 Some，取出值。

## fn after_marker(src: Bytes, at: Int, elements: List<Json>, marker: Int) -> Result<Step, JsonError>

元素之后：逗号给 Ok（循环再走一轮），闭方括号收尾，别的报错。

## fn parse_object(src: Bytes, at: Int, depth: Int) -> Result<Step, JsonError>

解析对象；at 指向开花括号。

## fn object_member(src: Bytes, at: Int, depth: Int, fields: Map<Text, Json>) -> Result<Step, JsonError>

解析对象的成员，循环到闭花括号。栈深只跟嵌套深度有关，跟成员个数无关。

```text
example object_member(text_bytes("x"), 0, 0, map_new()) => Err(JsonError.UnexpectedChar(0, "x"))
example object_member(text_bytes("\"a\":1}"), 0, 0, map_new()) => Ok(Step.At(Json.Object(map_new("a", Json.Number(1.0))), 6))
```

## enum ObjectLoop

ObjectLoop(Int, Map<Text, Json>, Int, Result<Step, JsonError>)

## fn object_start(fields: Map<Text, Json>, at: Int) -> ObjectLoop

从「读一个成员」开始。

## fn object_step(src: Bytes, state: ObjectLoop, depth: Int) -> ObjectLoop

读一个成员：键、冒号、值，再看到的是逗号还是闭花括号。

## fn read_key(src: Bytes, at: Int, fields: Map<Text, Json>, depth: Int) -> ObjectLoop

键必须是字符串；别的东西在这里就说清楚。

```text
example read_key(text_bytes("x"), 0, map_new(), 0) => ObjectLoop.ObjectLoop(2, map_new(), 0, Err(JsonError.UnexpectedChar(0, "x")))
example read_key(text_bytes(""), 0, map_new(), 0) => ObjectLoop.ObjectLoop(2, map_new(), 0, Err(JsonError.UnexpectedEnd))
```

## fn member_after_key(src: Bytes, at: Int, depth: Int, fields: Map<Text, Json>, keyValue: Json) -> ObjectLoop

键必须是一个字符串，后面必须跟冒号。

## fn member_after_colon(src: Bytes, at: Int, depth: Int, fields: Map<Text, Json>, key: Text) -> ObjectLoop

冒号之后是一个值。

## fn member_value(src: Bytes, at: Int, depth: Int, fields: Map<Text, Json>, key: Text) -> ObjectLoop

值解析完之后看分隔符。

## fn member_after_value(src: Bytes, at: Int, fields: Map<Text, Json>, key: Text, value: Json) -> ObjectLoop

成员之后：逗号继续、闭花括号收尾、别的失败。

## fn object_final(state: ObjectLoop) -> Bool

收尾或失败就不再来一轮。

## fn object_result(state: ObjectLoop) -> Result<Step, JsonError>

循环结束后的结果。

## fn object_has_a(source: Text) -> Bool

解析一个对象之后，里面确实有成员 a。

```text
example object_has_a("{\"a\":1}") => true
example object_has_a("{}") => false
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

只替换实际出现的转义字符；先转义反斜杠，不重扫后续新增的反斜杠。

```text
example quoted("") => "\"\""
example quoted("hi") => "\"hi\""
example quoted("a\"b") => "\"a\\\"b\""
example quoted("中\\\n\t
") => "\"中\\\\\\n\\t\\r\""
```

## fn render_array(items: List<Json>) -> Text

直接遍历列表，逗号分隔；把每项追加到可增长的文本。

```text
example render_array([]) => "[]"
example render_array([Json.Null]) => "[null]"
```

## fn render_object(fields: Map<Text, Json>) -> Text

直接按插入顺序遍历键和值，不另建键列表。

```text
example render_object(map_new()) => "{}"
```

## fn rendering_preserves_order(source: Text, expected: Text) -> Bool

打印对象时保留键的插入顺序，不按字母排序。

```text
example rendering_preserves_order("{\"z\":null, \"a\":true}", "{\"z\":null,\"a\":true}") => true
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

## enum JsonLine

JsonLine(Json, Option<JsonError>, Text, Bool)

## fn json_line_parse(line: Text) -> Option<JsonError>

这一行能解析吗？空白行不算错（JSONL 允许空行）。

```text
example json_line_parse("null") => None
example json_line_parse("  ") => None
example json_line_parse("x") => Some(JsonError.UnexpectedChar(0, "x"))
```

## fn is_blank(line: Text) -> Bool

整行只有空白。

```text
example is_blank("") => true
example is_blank(" \t
") => true
example is_blank(" x") => false
```

## fn main(out: Console) -> Unit

跑一遍 JSON，看实际输出。

## enum TextError

InvalidUtf8(Int)
