<!-- 由 tools/gen_stdlib_docs.py 生成：examples/tabular.ths 的 intent 与 example。不要手改。 -->

# tabular

edition 2027

## enum Column

Texts(List<Text>), Ints(List<Int>), Decimals(List<Decimal>), Floats(List<Float>)

## enum DataFrame

Frame(List<Text>, List<Column>)

## enum TabularError

NotUtf8(Int), UnterminatedQuote(Int), AfterQuote(Int), RaggedRow(Int, Int, Int), NoSuchColumn(Text), NotTextColumn(Text), NotDecimalColumn(Text), NotIntColumn(Text), BadDecimalCell(Text, Int), BadIntCell(Text, Int), BadFloatCell(Text, Int), LengthMismatch(Text, Int, Int), ColumnOutOfRange(Int, Int)

## fn byte_or(src: Bytes, at: Int) -> Int

取一个字节；越界给 -1。只在库内部用，公开的 API 里没有哨兵。

```text
example byte_or(text_bytes("A"), 0) => 65
example byte_or(text_bytes("A"), 7) => (-1)
```

## fn codepoint(cp: Int) -> Text

把一个码点编成 UTF-8 文本。测试数据只能这么造：语言没有反斜杠 r 转义，所以 CR(13) 与 BOM(65279) 都从码点来。

```text
example codepoint(65) => "A"
example codepoint(10) => "\n"
```

## fn skip_bom(src: Bytes) -> Int

跳过开头的 UTF-8 BOM；没有就是 0。

```text
example skip_bom(text_bytes("abc")) => 0
example skip_bom(text_bytes((codepoint(65279) + "abc"))) => 3
```

## fn has_byte(text: Text, want: Int) -> Bool

文本里有没有这个字节。按字节扫，因为 CR 写不成字面量。

```text
example has_byte("a,b", 44) => true
example has_byte("ab", 44) => false
```

## fn text_from_source(src: Bytes, from: Int, to: Int) -> Result<Text, TabularError>

把一段字节解成文本；不是合法 UTF-8 就是 NotUtf8(起始下标)。

```text
example text_from_source(text_bytes("ab"), 0, 2) => Ok("ab")
```

## fn keep(value: Text, want: Bool) -> Text

跳过不需要的列时不造文本：want 为假给空串。

```text
example keep("a", true) => "a"
example keep("a", false) => ""
```

## enum Span

Field(Int, Text, Int, Int, Int)

## fn span_kind(span: Span) -> Int

取扫描结果的种类码。

```text
example span_kind(Span.Field(0, "a", 0, 1, 2)) => 0
```

## fn span_value(span: Span) -> Text

取字段文本。

```text
example span_value(Span.Field(0, "a", 0, 1, 2)) => "a"
```

## fn span_next(span: Span) -> Int

取下一个位置。

```text
example span_next(Span.Field(0, "a", 0, 1, 2)) => 2
```

## fn span_from(span: Span) -> Int

取内容起点。

```text
example span_from(Span.Field(0, "a", 3, 4, 5)) => 3
```

## fn span_to(span: Span) -> Int

取内容终点（不含）。

```text
example span_to(Span.Field(0, "a", 3, 4, 5)) => 4
```

## fn is_quote(b: Int) -> Bool

双引号。

```text
example is_quote(34) => true
example is_quote(39) => false
```

## fn is_comma(b: Int) -> Bool

逗号。

```text
example is_comma(44) => true
```

## fn is_row_end(b: Int) -> Bool

行尾：CR 或 LF。

```text
example is_row_end(13) => true
example is_row_end(10) => true
example is_row_end(44) => false
```

## fn after_cr(src: Bytes, at: Int) -> Int

CR 之后的下标：`\r\n` 吃掉两个字节，单独的 `\r` 吃一个。

```text
example after_cr(text_bytes((codepoint(13) + "\n")), 0) => 2
example after_cr(text_bytes((codepoint(13) + "x")), 0) => 1
```

## fn row_end_next(src: Bytes, at: Int) -> Int

从行尾那个字节（at）算下一行的起点。

```text
example row_end_next(text_bytes((codepoint(13) + "\n")), 0) => 2
example row_end_next(text_bytes("\n"), 0) => 1
```

## fn unquote(content: Text) -> Text

把引号字段里成对的引号压成一颗。用 text_replace，不走下标 —— 走下标就要自己换算码点与字节。

```text
example unquote("a\"\"b") => "a\"b"
example unquote("ab") => "ab"
```

## fn bare_end(src: Bytes, at: Int) -> Int

裸字段的内容结束位置：第一个逗号或行尾或文件尾。

```text
example bare_end(text_bytes("ab,c"), 0) => 2
example bare_end(text_bytes("ab"), 0) => 2
example bare_end(text_bytes((("ab" + codepoint(13)) + "\n")), 0) => 2
```

## fn quoted_close(src: Bytes, at: Int) -> Int

开引号之后的闭合引号位置；`""` 是转义、跳过；没闭合给 -1。

```text
example quoted_close(text_bytes("\"ab\""), 0) => 3
example quoted_close(text_bytes("\"a\"\"b\""), 0) => 5
example quoted_close(text_bytes("\"ab"), 0) => (-1)
```

## fn bare_span(src: Bytes, at: Int, want: Bool) -> Span

裸字段：读到逗号/行尾/文件尾。裸字段里的引号就是普通字符。

```text
example bare_span(text_bytes("ab,c"), 0, true) => Span.Field(0, "ab", 0, 2, 3)
example bare_span(text_bytes("ab"), 0, true) => Span.Field(1, "ab", 0, 2, 2)
example bare_span(text_bytes("a\"b,c"), 0, true) => Span.Field(0, "a\"b", 0, 3, 4)
```

## fn after_quote_span(src: Bytes, at: Int, close: Int) -> Span

闭引号之后：只能是逗号、行尾或文件尾。

```text
example after_quote_span(text_bytes("\"a\",b"), 0, 2) => Span.Field(0, "", 1, 2, 4)
example after_quote_span(text_bytes("\"a\"x"), 0, 2) => Span.Field(3, "", 1, 2, 3)
example after_quote_span(text_bytes("\"a\""), 0, 2) => Span.Field(1, "", 1, 2, 3)
```

## fn quoted_content(src: Bytes, at: Int, close: Int, want: Bool) -> Span

解引号字段的内容，再判后面的字节。

```text
example quoted_content(text_bytes("\"ab\""), 0, 3, true) => Span.Field(1, "ab", 1, 3, 4)
```

## fn quoted_span(src: Bytes, at: Int, want: Bool) -> Span

引号字段：内容可以含逗号和换行。

```text
example quoted_span(text_bytes("\"a,b\",c"), 0, true) => Span.Field(0, "a,b", 1, 4, 6)
example quoted_span(text_bytes("\"a"), 0, true) => Span.Field(2, "", 0, 0, 0)
```

## fn field_at(src: Bytes, at: Int, want: Bool) -> Span

扫一个字段。开引号走引号路径，其它都走裸路径。

```text
example field_at(text_bytes("ab,c"), 0, true) => Span.Field(0, "ab", 0, 2, 3)
example field_at(text_bytes("\"ab\",c"), 0, true) => Span.Field(0, "ab", 1, 3, 5)
example field_at(text_bytes(""), 0, true) => Span.Field(1, "", 0, 0, 0)
```

## fn scan_error(kind: Int, at: Int) -> TabularError

把内部的种类码变成公开的错误。

```text
example scan_error(2, 7) => TabularError.UnterminatedQuote(7)
example scan_error(3, 7) => TabularError.AfterQuote(7)
example scan_error(4, 7) => TabularError.NotUtf8(7)
```

## enum RowScan

Row(List<Text>, Int)

## fn read_row(src: Bytes, at: Int, want: Bool) -> Result<RowScan, TabularError>

读一整行。字段循环用 while（行数上百万，递归会爆栈），错误靠种类码带出来。

```text
example read_row(text_bytes("a,b\n"), 0, true) => Ok(RowScan.Row(["a", "b"], 4))
example read_row(text_bytes("a,b"), 0, true) => Ok(RowScan.Row(["a", "b"], 3))
example read_row(text_bytes("\"a"), 0, true) => Err(TabularError.UnterminatedQuote(0))
example read_row(text_bytes((("a" + codepoint(13)) + "\nb")), 0, true) => Ok(RowScan.Row(["a"], 3))
```

## fn row_ok(got: Result<RowScan, TabularError>) -> Bool

这一行读成功了吗。

```text
example row_ok(Ok(RowScan.Row([], 0))) => true
example row_ok(Err(TabularError.NotUtf8(0))) => false
```

## fn row_values(got: Result<RowScan, TabularError>) -> List<Text>

这一行的字段；失败时是空表。

```text
example row_values(Ok(RowScan.Row(["a"], 2))) => ["a"]
example row_values(Err(TabularError.NotUtf8(0))) => []
```

## fn row_next(got: Result<RowScan, TabularError>) -> Int

下一行的起点；失败时是 -1。

```text
example row_next(Ok(RowScan.Row(["a"], 2))) => 2
example row_next(Err(TabularError.NotUtf8(0))) => (-1)
```

## fn row_error(got: Result<RowScan, TabularError>) -> TabularError

这一行的错误；成功时给一个占位（调用方只在失败时用它）。

```text
example row_error(Err(TabularError.NotUtf8(3))) => TabularError.NotUtf8(3)
```

## enum RowStream

Stream(Text, Bool)

## fn row_complete(src: Bytes, want: Bool) -> Bool

这段字节里已经有一整行了吗（引号闭合与否由扫描器判断）。

```text
example row_complete(text_bytes("a,b\n"), true) => true
example row_complete(text_bytes("a,b"), true) => true
example row_complete(text_bytes("\"a,b"), true) => false
example row_complete(text_bytes("\"a\nb\",c\n"), true) => true
example row_complete(text_bytes("\"a\nb\""), true) => true
```

## fn step_rest(step: RowStream) -> Text

这一条剩下的缓冲。

## fn step_done(step: RowStream) -> Bool

是不是已经读到 EOF。

## fn more_bytes(fs: Fs, rd: FileReader, buffered: Text, maxBytes: Int, chunk: Bytes) -> Result<RowStream, IoError>

这一块是空的就到此为止；否则解成文本拼上，继续读。

## fn is_unterminated(got: Result<RowScan, TabularError>) -> Bool

扫描器是不是报「引号没闭合」（说明这一行还没读完）。

```text
example is_unterminated(Err(TabularError.UnterminatedQuote(3))) => true
example is_unterminated(Err(TabularError.NotUtf8(3))) => false
```

## fn next_line(fs: Fs, rd: FileReader, buffered: Text, maxBytes: Int) -> Result<RowStream, IoError>

继续读，直到缓冲里有一整行（或 EOF）。读到的字节直接拼到缓冲末尾。

## enum Split

Split(Text, Text, Bool)

## fn split_row(buffered: Text, want: Bool) -> Split

切出第一条完整行，剩下的留给下一次。切点由扫描器给；扫描失败就整段当最后一行。

```text
example split_row("a,b\nc,d\n", false) => Split.Split("a,b\n", "c,d\n", false)
example split_row("a,b", false) => Split.Split("a,b", "", false)
example split_row("", false) => Split.Split("", "", false)
```

## enum Fill

Filled(Text, Text, Bool)

## fn after_read(fs: Fs, rd: FileReader, maxBytes: Int, want: Bool, step: RowStream) -> Fill

读到 EOF 就把缓冲里剩下的当成最后一行；否则继续填。

## fn finish(buffered: Text, want: Bool) -> Fill

没有更多字节了：缓冲里剩下的就是最后一行（可能是空的）。

## fn fill_row(fs: Fs, rd: FileReader, buffered: Text, maxBytes: Int, want: Bool) -> Fill

缓冲里还不完整就继续读，直到有一整行或 EOF。

## fn row_line(fill: Fill) -> Text

这一次读到的完整行。

## fn row_rest(fill: Fill) -> Text

留给下一次的缓冲。

## fn row_eof(fill: Fill) -> Bool

是不是已经没有更多字节了。

## enum Cursor

Cursor(Option<Text>, Text)

## fn csv_stream_reader(fs: Fs, rd: FileReader, buffered: Text, maxBytes: Int) -> Result<Cursor, IoError>

读下一条完整行（原始文本，未解析）；EOF 是 Cursor(None, "")。引号字段跨行时会把需要的行拼进来。第二个返回值是还没消费的缓冲，下一次要带回来。

## fn cursor_of(line: Text, rest: Text) -> Result<Cursor, IoError>

空行且没有剩余 = EOF；否则交回这一行与剩余缓冲。

## fn csv_parse(source: Bytes) -> Result<DataFrame, TabularError>

解析 CSV：RFC 4180 的引号规则，另加 BOM 与 CRLF/LF/CR 三种行尾。表头是第一行，每列都是 Texts。

```text
example csv_parse(text_bytes("")) => Ok(DataFrame.Frame([], []))
example csv_parse(text_bytes("a,b\n1,2\n")) => Ok(DataFrame.Frame(["a", "b"], [Column.Texts(["1"]), Column.Texts(["2"])]))
example csv_parse(text_bytes("a,b")) => Ok(DataFrame.Frame(["a", "b"], [Column.Texts([]), Column.Texts([])]))
example csv_parse(text_bytes("a\n\n")) => Ok(DataFrame.Frame(["a"], [Column.Texts([""])]))
```

## fn csv_parse_crlf() -> Bool

CRLF 行尾与 LF 行尾解析出同一张表。

```text
example csv_parse_crlf() => true
```

## fn csv_parse_cr_only() -> Bool

单独的 CR 也是行尾（老 Mac 导出）。

```text
example csv_parse_cr_only() => true
```

## fn csv_parse_bom() -> Bool

开头的 BOM 被跳过，不会混进第一个表头名字。

```text
example csv_parse_bom() => true
```

## fn collect_frame(source: Bytes, head: RowScan) -> Result<DataFrame, TabularError>

读数据行，再做转置。转置是 O(行×列)，比逐行往列里追加少一次 O(n²)。

```text
example collect_frame(text_bytes("a\n"), RowScan.Row(["a"], 2)) => Ok(DataFrame.Frame(["a"], [Column.Texts([])]))
```

## fn collect_rows(src: Bytes, at: Int, cols: Int) -> Result<List<List<Text>>, TabularError>

一行一行读到文件尾；列数不齐是 RaggedRow（不补、不截断）。

```text
example collect_rows(text_bytes(""), 0, 2) => Ok([])
example collect_rows(text_bytes("1,2\n"), 0, 2) => Ok([["1", "2"]])
example collect_rows(text_bytes("1\n"), 0, 2) => Err(TabularError.RaggedRow(1, 2, 1))
```

## fn text_cell(row: List<Text>, at: Int) -> Text

一行里的第 at 个格子；越界给空串。

```text
example text_cell(["a", "b"], 1) => "b"
example text_cell(["a"], 5) => ""
```

## fn row_at(rows: List<List<Text>>, at: Int) -> List<Text>

第 at 行；越界给空行。

```text
example row_at([["a"]], 0) => ["a"]
example row_at([], 0) => []
```

## fn transpose_col(rows: List<List<Text>>, c: Int) -> List<Text>

取第 c 列：逐行取同一个位置，本地 let 累加，线性。

```text
example transpose_col([["1", "2"]], 1) => ["2"]
```

## fn transpose(rows: List<List<Text>>, cols: Int) -> List<Column>

行式 → 列式。每列从一个函数级的本地 let 起手（循环体里不能建带注解的空列表）。

```text
example transpose([["1", "2"]], 2) => [Column.Texts(["1"]), Column.Texts(["2"])]
example transpose([], 0) => []
```

## fn frame_header(frame: DataFrame) -> List<Text>

表头。

```text
example frame_header(DataFrame.Frame(["a"], [])) => ["a"]
```

## fn frame_columns(frame: DataFrame) -> List<Column>

全部列。

```text
example frame_columns(DataFrame.Frame([], [])) => []
```

## fn col_len(col: Column) -> Int

一列有多少个格子。

```text
example col_len(Column.Texts([])) => 0
example col_len(Column.Ints([1, 2, 3])) => 3
```

## fn frame_cols(frame: DataFrame) -> Int

列数。表头是权威：列数就是表头的长度（0 列的表也一样）。

```text
example frame_cols(DataFrame.Frame(["a", "b"], [])) => 2
example frame_cols(DataFrame.Frame([], [])) => 0
```

## fn frame_rows(frame: DataFrame) -> Int

行数：取第一列的长度；没有列就是 0（0 列的表没有行）。

```text
example frame_rows(DataFrame.Frame([], [])) => 0
example frame_rows(DataFrame.Frame(["a"], [Column.Texts(["1", "2"])])) => 2
```

## fn text_at(col: Column, at: Int) -> Text

第 at 个格子的文本形式；越界给空串。序列化走它。

```text
example text_at(Column.Texts(["a"]), 0) => "a"
example text_at(Column.Ints([7]), 0) => "7"
example text_at(Column.Ints([7]), 3) => ""
```

## fn column_index(header: List<Text>, name: Text) -> Int

按名字找列；找不到给 -1。重名时取第一个。

```text
example column_index(["a", "b"], "b") => 1
example column_index(["a"], "z") => (-1)
```

## fn frame_column_at(frame: DataFrame, at: Int) -> Option<Column>

按位置取一列；越界是 None。

```text
example frame_column_at(DataFrame.Frame(["a"], [Column.Texts(["1"])]), 0) => Some(Column.Texts(["1"]))
example frame_column_at(DataFrame.Frame([], []), 0) => None
```

## fn frame_column(frame: DataFrame, name: Text) -> Option<Column>

按名字取一列；没有这个名字是 None。

```text
example frame_column(DataFrame.Frame(["a"], [Column.Texts(["1"])]), "a") => Some(Column.Texts(["1"]))
example frame_column(DataFrame.Frame(["a"], [Column.Texts(["1"])]), "z") => None
```

## fn csv_quote(cell: Text) -> Text

需要时加引号：含逗号、引号、LF 或 CR。引号字段里的引号写成两颗。

```text
example csv_quote("ab") => "ab"
example csv_quote("a,b") => "\"a,b\""
example csv_quote("a\"b") => "\"a\"\"b\""
example csv_quote("a\nb") => "\"a\nb\""
```

## fn csv_quote_cr() -> Bool

含 CR 的字段也要加引号，否则读回来会多出一行。

```text
example csv_quote_cr() => true
```

## fn csv_line(cells: List<Text>) -> Text

一行文本，末尾带 LF；0 列的表头不写任何东西（空表就是空串）。

```text
example csv_line(["a", "b"]) => "a,b\n"
example csv_line([]) => ""
```

## fn csv_row_line(cols: List<Column>, row: Int) -> Text

一行数据：逐列取文本、必要时加引号，末尾 LF。

```text
example csv_row_line([Column.Texts(["1", "2"])], 0) => "1\n"
example csv_row_line([Column.Texts(["1"]), Column.Ints([5])], 0) => "1,5\n"
```

## fn csv_text(frame: DataFrame) -> Text

把表写成 CSV 文本。行尾一律 LF，引号只在需要时加，空表是空串。

```text
example csv_text(DataFrame.Frame([], [])) => ""
example csv_text(DataFrame.Frame(["a", "b"], [Column.Texts(["1"]), Column.Texts(["2"])])) => "a,b\n1,2\n"
example csv_text(DataFrame.Frame(["a"], [Column.Texts(["1,2", "x"])])) => "a\n\"1,2\"\nx\n"
```

## fn frame_of(found: Result<DataFrame, TabularError>) -> DataFrame

把 Result 里的表取出来；失败给空表（只在已经确认成功的地方用）。

```text
example frame_of(Ok(DataFrame.Frame([], []))) => DataFrame.Frame([], [])
```

## fn csv_round_trip(frame: DataFrame) -> Bool

验收①：`csv_parse(csv_text(frame))` 与 frame 相等（表头、列数、每格都比）。

```text
example csv_round_trip(DataFrame.Frame([], [])) => true
example csv_round_trip(DataFrame.Frame(["a", "b"], [Column.Texts(["1", ""]), Column.Texts(["", "x"])])) => true
example csv_round_trip(DataFrame.Frame(["a"], [Column.Texts(["1,2", "3\"4", "5\n6", ""])])) => true
```

## fn csv_round_trip_cr() -> Bool

含 CR 的格子也往返一致（序列化会加引号）。

```text
example csv_round_trip_cr() => true
```

## fn csv_idempotent(source: Bytes) -> Bool

验收①的文本侧：写出去、读回来、再写出去，两份文本逐字节相同（行尾规范化、去掉 BOM）。

```text
example csv_idempotent(text_bytes("a,b\n1,2\n")) => true
```

## fn csv_idempotent_crlf() -> Bool

CRLF 输入规范化成 LF 输出之后，再写一遍不变。

```text
example csv_idempotent_crlf() => true
```

## fn d(text: Text) -> Decimal

构造 `Decimal` 的简写。只给例子用 —— 生产代码里应当 match `decimal_from_text` 的 `Option`。

```text
example d("1.5") => decimal_unwrap(decimal_from_text("1.5"))
```

## fn decimal_or(found: Option<Decimal>) -> Decimal

把 `Option` 里的 `Decimal` 取出来；`None` 给 0（调用方要先判过缺失）。

```text
example decimal_or(decimal_from_text("1.5")) => decimal_unwrap(decimal_from_text("1.5"))
example decimal_or(decimal_from_text("x")) => decimal_unwrap(decimal_from_text("0"))
```

## fn decimal_missing(found: Option<Decimal>) -> Bool

`Option<Decimal>` 是不是 `None`。

```text
example decimal_missing(decimal_from_text("1.5")) => false
example decimal_missing(decimal_from_text("x")) => true
```

## fn int_missing(found: Option<Int>) -> Bool

`Option<Int>` 是不是 `None`。

```text
example int_missing(text_to_int("7")) => false
example int_missing(text_to_int("x")) => true
```

## fn int_or(found: Option<Int>) -> Int

把 `Option` 里的 `Int` 取出来；`None` 给 0。

```text
example int_or(text_to_int("7")) => 7
example int_or(text_to_int("x")) => 0
```

## fn float_or(found: Option<Float>) -> Float

把 `Option` 里的 `Float` 取出来；`None` 给 0.0。

```text
example float_or(text_to_float("1.5")) => 1.5
example float_or(text_to_float("x")) => 0.0
```

## fn float_missing(found: Option<Float>) -> Bool

`Option<Float>` 是不是 `None`。

```text
example float_missing(text_to_float("1.5")) => false
example float_missing(text_to_float("x")) => true
```

## fn min_int(a: Int, b: Int) -> Int

小的那个。

```text
example min_int(3, 5) => 3
example min_int(5, 3) => 3
```

## fn is_digit(b: Int) -> Bool

ASCII 数字。

```text
example is_digit(48) => true
example is_digit(57) => true
example is_digit(47) => false
```

## fn pad_four(frac: Int, decimals: Int) -> Int

把小数部分撑到 4 位：`0.5` 的 5 要变成 5000。

```text
example pad_four(5, 1) => 5000
example pad_four(4500, 4) => 4500
```

## fn scaled_decimal(negative: Bool, whole: Int, frac: Int, decimals: Int) -> Option<Decimal>

用整数部分和小数部分拼一个 `Decimal`：`w + f/10000`，两步都精确，不经过文本。

```text
example scaled_decimal(false, 1, 5000, 4) => decimal_from_text("1.5")
example scaled_decimal(true, 1, 5000, 4) => decimal_from_text("-1.5")
```

## fn decimal_from_bytes(src: Bytes, from: Int, to: Int) -> Option<Decimal>

把一段字节按 `decimal_from_text` 的同一套规则解成 `Decimal`。大文件路径靠它省掉每格一个 `Text`；两条路径的答案必须一样（见 decimal_paths_agree）。

```text
example decimal_from_bytes(text_bytes("1.25"), 0, 4) => decimal_from_text("1.25")
example decimal_from_bytes(text_bytes("+1.25"), 0, 5) => decimal_from_text("+1.25")
example decimal_from_bytes(text_bytes("-0.5"), 0, 4) => decimal_from_text("-0.5")
example decimal_from_bytes(text_bytes("1.25000"), 0, 7) => None
example decimal_from_bytes(text_bytes("x"), 0, 1) => None
example decimal_from_bytes(text_bytes(""), 0, 0) => None
```

## fn int_from_bytes(src: Bytes, from: Int, to: Int) -> Option<Int>

把一段字节解成 `Int`。累加上界取 `922337203685477579`（i64 末端留余量），越界给 None —— **保守拒绝**，不静默回绕。

```text
example int_from_bytes(text_bytes("123"), 0, 3) => text_to_int("123")
example int_from_bytes(text_bytes("+7"), 0, 2) => text_to_int("+7")
example int_from_bytes(text_bytes("-7"), 0, 2) => text_to_int("-7")
example int_from_bytes(text_bytes("1x"), 0, 2) => None
example int_from_bytes(text_bytes(""), 0, 0) => None
```

## fn decimal_paths_agree() -> Bool

同一批文本，`decimal_from_text` 与 `decimal_from_bytes` 逐位一致 —— 这是「小文件走 Text、大文件走 Bytes」不会给出两个答案的前提。

```text
example decimal_paths_agree() => true
```

## fn int_paths_agree() -> Bool

`text_to_int` 与 `int_from_bytes` 在一般范围内的答案一致（i64 末端是保守拒绝，见 int_from_bytes）。

```text
example int_paths_agree() => true
```

## fn cast_decimal(xs: List<Text>, name: Text) -> Result<Column, TabularError>

逐格 `decimal_from_text`；哪一行不是数就报那一行。

```text
example cast_decimal(["1.5"], "a") => Ok(Column.Decimals([decimal_unwrap(decimal_from_text("1.5"))]))
example cast_decimal(["1.5", "x"], "a") => Err(TabularError.BadDecimalCell("a", 1))
```

## fn cast_int(xs: List<Text>, name: Text) -> Result<Column, TabularError>

逐格 `text_to_int`；哪一行不是整数就报那一行。

```text
example cast_int(["7"], "a") => Ok(Column.Ints([7]))
example cast_int(["7", "-"], "a") => Err(TabularError.BadIntCell("a", 1))
```

## fn cast_float(xs: List<Text>, name: Text) -> Result<Column, TabularError>

逐格 `text_to_float`；哪一行不是浮点数就报那一行。

```text
example cast_float(["1.5"], "a") => Ok(Column.Floats([1.5]))
example cast_float(["x"], "a") => Err(TabularError.BadFloatCell("a", 0))
```

## fn column_to_decimals(name: Text, col: Column) -> Result<Column, TabularError>

文本列提升成 `Decimal` 列。已经是 `Decimals` 的原样返回；其它类型**不隐式转换**，报 NotTextColumn。

```text
example column_to_decimals("a", Column.Texts(["1.5"])) => Ok(Column.Decimals([decimal_unwrap(decimal_from_text("1.5"))]))
example column_to_decimals("a", Column.Ints([1])) => Err(TabularError.NotTextColumn("a"))
example column_to_decimals("a", Column.Decimals([])) => Ok(Column.Decimals([]))
```

## fn column_to_ints(name: Text, col: Column) -> Result<Column, TabularError>

文本列提升成 `Int` 列。

```text
example column_to_ints("a", Column.Texts(["7"])) => Ok(Column.Ints([7]))
example column_to_ints("a", Column.Decimals([])) => Err(TabularError.NotTextColumn("a"))
```

## fn column_to_floats(name: Text, col: Column) -> Result<Column, TabularError>

文本列提升成 `Float` 列。

```text
example column_to_floats("a", Column.Texts(["1.5"])) => Ok(Column.Floats([1.5]))
```

## fn set_column(cols: List<Column>, at: Int, col: Column) -> List<Column>

按位置换一列。

```text
example set_column([Column.Texts([])], 0, Column.Ints([1])) => [Column.Ints([1])]
```

## fn frame_with_column(frame: DataFrame, name: Text, col: Column) -> DataFrame

换掉名叫 name 的那一列；找不到就不动。表头不变。

```text
example frame_with_column(DataFrame.Frame(["a"], [Column.Texts(["1"])]), "a", Column.Ints([1])) => DataFrame.Frame(["a"], [Column.Ints([1])])
```

## fn frame_promote_decimal(frame: DataFrame, name: Text) -> Result<DataFrame, TabularError>

把一列提升成 `Decimal` 并放回表里 —— 聚合前必须先做这一步，因为 CSV 不推断类型。

```text
example frame_promote_decimal(DataFrame.Frame(["a"], [Column.Texts(["1.5"])]), "a") => Ok(DataFrame.Frame(["a"], [Column.Decimals([decimal_unwrap(decimal_from_text("1.5"))])]))
example frame_promote_decimal(DataFrame.Frame(["a"], [Column.Texts(["1.5"])]), "z") => Err(TabularError.NoSuchColumn("z"))
```

## fn frame_promote_int(frame: DataFrame, name: Text) -> Result<DataFrame, TabularError>

把一列提升成 `Int` 并放回表里。

```text
example frame_promote_int(DataFrame.Frame(["a"], [Column.Texts(["7"])]), "a") => Ok(DataFrame.Frame(["a"], [Column.Ints([7])]))
```

## fn pick_decimal(old: Decimal, value: Decimal, mode: Int) -> Decimal

聚合的一步：mode 0 = 求和，1 = 最大，2 = 最小。

```text
example pick_decimal(d("1"), d("2"), 0) => decimal_unwrap(decimal_from_text("3"))
example pick_decimal(d("1"), d("2"), 1) => decimal_unwrap(decimal_from_text("2"))
example pick_decimal(d("1"), d("2"), 2) => decimal_unwrap(decimal_from_text("1"))
```

## fn pick_int(old: Int, value: Int, mode: Int) -> Int

同上，`Int` 版。

```text
example pick_int(1, 2, 0) => 3
example pick_int(1, 2, 1) => 2
example pick_int(1, 2, 2) => 1
```

## fn decimal_at(values: List<Decimal>, at: Int) -> Decimal

第 at 个 `Decimal`；越界给 0。

```text
example decimal_at([d("1.5")], 0) => decimal_unwrap(decimal_from_text("1.5"))
example decimal_at([], 3) => decimal_unwrap(decimal_from_text("0"))
```

## fn int_at(values: List<Int>, at: Int) -> Int

第 at 个 `Int`；越界给 0。

```text
example int_at([7], 0) => 7
example int_at([], 3) => 0
```

## fn group_count(keys: List<Text>) -> Map<Text, Int>

分组计数。桶的顺序是键**首次出现**的顺序（`Map` 是插入序，所以输出可复现）。

```text
example group_count([]) => map_new()
```

## fn group_decimal(keys: List<Text>, values: List<Decimal>, mode: Int) -> Map<Text, Decimal>

按 keys 分组、对 values 做 mode 指定的聚合。两列长度不等时只处理公共前缀；表上那一层（frame_group_decimal）会先校验长度。

```text
example group_decimal([], [], 0) => map_new()
```

## fn group_int(keys: List<Text>, values: List<Int>, mode: Int) -> Map<Text, Int>

`Int` 版分组聚合。

```text
example group_int([], [], 0) => map_new()
```

## fn groups_decimal_text(m: Map<Text, Decimal>) -> List<Text>

把分组结果渲染成插入序的 `key=值` 列表。例子用它钉住期望值 —— 非空 `Map` 写不成字面量。

```text
example groups_decimal_text(map_new()) => []
```

## fn groups_int_text(m: Map<Text, Int>) -> List<Text>

同上，`Int` 版。

```text
example groups_int_text(map_new()) => []
```

## fn length_guard(name: Text, left: Int, right: Int) -> Result<Int, TabularError>

两列必须一样长；否则报 LengthMismatch（不静默截断）。

```text
example length_guard("a", 2, 2) => Ok(2)
example length_guard("a", 2, 3) => Err(TabularError.LengthMismatch("a", 2, 3))
```

## fn decimal_pair(keyCol: Column, valueCol: Column, key: Text, value: Text, mode: Int) -> Result<Map<Text, Decimal>, TabularError>

键列必须是 `Texts`、值列必须是 `Decimals`，还要一样长。

```text
example decimal_pair(Column.Texts([]), Column.Decimals([]), "r", "v", 0) => Ok(map_new())
example decimal_pair(Column.Texts([]), Column.Ints([]), "r", "v", 0) => Err(TabularError.NotDecimalColumn("v"))
example decimal_pair(Column.Ints([]), Column.Decimals([]), "r", "v", 0) => Err(TabularError.NotTextColumn("r"))
example decimal_pair(Column.Texts(["a"]), Column.Decimals([]), "r", "v", 0) => Err(TabularError.LengthMismatch("v", 1, 0))
```

## fn int_pair(keyCol: Column, valueCol: Column, key: Text, value: Text, mode: Int) -> Result<Map<Text, Int>, TabularError>

`Int` 版的两列校验。

```text
example int_pair(Column.Texts([]), Column.Ints([]), "r", "v", 0) => Ok(map_new())
example int_pair(Column.Texts([]), Column.Decimals([]), "r", "v", 0) => Err(TabularError.NotIntColumn("v"))
```

## fn frame_group_count(frame: DataFrame, key: Text) -> Result<Map<Text, Int>, TabularError>

按 key 列分组计数。

```text
example frame_group_count(DataFrame.Frame([], []), "z") => Err(TabularError.NoSuchColumn("z"))
```

## fn frame_group_decimal(frame: DataFrame, key: Text, value: Text, mode: Int) -> Result<Map<Text, Decimal>, TabularError>

按 key 列分组、对 value 列聚合。value 列必须已经是 `Decimal`（先 frame_promote_decimal）—— CSV 不推断类型。

```text
example frame_group_decimal(DataFrame.Frame([], []), "r", "v", 0) => Err(TabularError.NoSuchColumn("r"))
```

## fn frame_group_int(frame: DataFrame, key: Text, value: Text, mode: Int) -> Result<Map<Text, Int>, TabularError>

按 key 列分组、对 value 列做 `Int` 聚合。

```text
example frame_group_int(DataFrame.Frame([], []), "r", "v", 0) => Err(TabularError.NoSuchColumn("r"))
```

## fn frame_unwrap(found: Result<Map<Text, Decimal>, TabularError>) -> Map<Text, Decimal>

把 `Result<Map<Text, Decimal>, _>` 取出来；失败给空 Map（只在已确认成功处用）。

```text
example frame_unwrap(Ok(map_new())) => map_new()
```

## fn frame_unwrap_int(found: Result<Map<Text, Int>, TabularError>) -> Map<Text, Int>

同上，`Int` 版。

```text
example frame_unwrap_int(Ok(map_new())) => map_new()
```

## fn frame_unwrap_frame(found: Result<DataFrame, TabularError>) -> DataFrame

把 `Result<DataFrame, _>` 取出来；失败给空表（只给例子用）。

```text
example frame_unwrap_frame(Ok(DataFrame.Frame([], []))) => DataFrame.Frame([], [])
```

## fn sample_frame() -> DataFrame

例子用的表：地区 + 金额（已提升成 Decimal）。东 10、西 5、东 20。

```text
example sample_frame() => DataFrame.Frame(["r", "v"], [Column.Texts(["east", "west", "east"]), Column.Decimals([decimal_unwrap(decimal_from_text("10")), decimal_unwrap(decimal_from_text("5")), decimal_unwrap(decimal_from_text("20"))])])
```

## fn sample_frame_int() -> DataFrame

整数金额版。

```text
example sample_frame_int() => DataFrame.Frame(["r", "v"], [Column.Texts(["east", "west", "east"]), Column.Ints([10, 5, 20])])
```

## fn sample_csv() -> Text

一份最小 CSV：表头 r,v + 三行。表上路径与扫描路径都拿它做对拍。（返回 Text 不返回 Bytes，因为 `text_bytes` 不能在期望值里求值。）

```text
example sample_csv() => "r,v\neast,10\nwest,5\neast,20\n"
```

## fn promote_v(frame: DataFrame) -> DataFrame

把 v 列提升成 Decimal；失败给原表（只给例子用）。

```text
example promote_v(DataFrame.Frame([], [])) => DataFrame.Frame([], [])
```

## fn promote_i(frame: DataFrame) -> DataFrame

把 v 列提升成 Int；失败给原表（只给例子用）。

```text
example promote_i(DataFrame.Frame([], [])) => DataFrame.Frame([], [])
```

## fn case_sum_decimal() -> List<Text>

东 10+20=30、西 5；顺序按首次出现。

```text
example case_sum_decimal() => ["east=30.0000", "west=5.0000"]
```

## fn case_max_decimal() -> List<Text>

最大值。

```text
example case_max_decimal() => ["east=20.0000", "west=5.0000"]
```

## fn case_min_decimal() -> List<Text>

最小值。

```text
example case_min_decimal() => ["east=10.0000", "west=5.0000"]
```

## fn case_sum_int() -> List<Text>

`Int` 版求和。

```text
example case_sum_int() => ["east=30", "west=5"]
```

## fn case_max_int() -> List<Text>

`Int` 版最大值。

```text
example case_max_int() => ["east=20", "west=5"]
```

## fn case_min_int() -> List<Text>

`Int` 版最小值。

```text
example case_min_int() => ["east=10", "west=5"]
```

## fn case_count() -> List<Text>

分组计数。

```text
example case_count() => ["east=2", "west=1"]
```

## fn case_promote_then_group() -> List<Text>

CSV 那条完整的路：解析 → 提升列 → 分组求和。

```text
example case_promote_then_group() => ["east=30.0000", "west=5.0000"]
```

## fn case_bad_column() -> Bool

值列没提升就聚合，报 NotDecimalColumn 而不是给出一个错数。

```text
example case_bad_column() => true
```

## fn case_bad_cell() -> Bool

有一格不是数：报那一行，不做「跳过坏行」那种猜。

```text
example case_bad_cell() => true
```

## fn scan_table_decimal(source: Bytes, key: Int, value: Int, mode: Int) -> Result<Map<Text, Decimal>, TabularError>

一趟扫描：跳过表头，边读边聚合，不建 DataFrame。这是 1 GB 那条路的实现（设计稿 §5）。

```text
example scan_table_decimal(text_bytes(""), 0, 1, 0) => Ok(map_new())
example scan_table_decimal(text_bytes("r,v\n"), 0, 1, 0) => Ok(map_new())
example scan_table_decimal(text_bytes("r,v\neast,10\n"), 0, 2, 0) => Err(TabularError.ColumnOutOfRange(2, 2))
```

## fn scan_table_int(source: Bytes, key: Int, value: Int, mode: Int) -> Result<Map<Text, Int>, TabularError>

一趟扫描的 `Int` 版。

```text
example scan_table_int(text_bytes(""), 0, 1, 0) => Ok(map_new())
```

## fn scan_table_count(source: Bytes, key: Int) -> Result<Map<Text, Int>, TabularError>

一趟扫描的分组计数（不需要值列）。

```text
example scan_table_count(text_bytes(""), 0) => Ok(map_new())
```

## fn scan_unwrap(found: Result<Map<Text, Decimal>, TabularError>) -> Map<Text, Decimal>

把扫描结果取出来；失败给空 Map（只给例子用）。

```text
example scan_unwrap(Ok(map_new())) => map_new()
```

## fn scan_unwrap_int(found: Result<Map<Text, Int>, TabularError>) -> Map<Text, Int>

同上，`Int` 版。

```text
example scan_unwrap_int(Ok(map_new())) => map_new()
```

## fn paths_agree_decimal() -> Bool

验收②：同一份 CSV，**表上**聚合与**一趟扫描**聚合给出同一个结果。这是「大文件走快路不改变答案」的可执行证明。

```text
example paths_agree_decimal() => true
```

## fn paths_agree_int() -> Bool

同上，`Int` 版。

```text
example paths_agree_int() => true
```

## fn paths_agree_max() -> Bool

最大值也一致。

```text
example paths_agree_max() => true
```

## fn paths_agree_count() -> Bool

计数也一致。

```text
example paths_agree_count() => true
```

## fn join_text(parts: List<Text>) -> Text

用 `|` 连起来；例子用它把三个结果塞进一行期望值。

```text
example join_text([]) => ""
example join_text(["a", "b"]) => "a|b"
```

## fn scan_cases() -> List<Text>

扫描路径的三个用例排在一起：求和、最大、计数。

```text
example scan_cases() => ["east=30.0000|west=5.0000", "east=20.0000|west=5.0000", "east=2|west=1"]
```

## fn scan_rejects_ragged() -> Bool

扫描路径也校验列数，不静默跳过坏行。

```text
example scan_rejects_ragged() => true
```

## fn scan_rejects_bad_cell() -> Bool

扫描路径也认不出数就报行号。

```text
example scan_rejects_bad_cell() => true
```

## fn parquet_available() -> Bool

Parquet / Arrow 接上了没有。**现在恒为 false** —— 本机没有任何 Arrow 或 Parquet 库，而且 4.1 的跨界类型白名单装不下 Arrow C Data Interface 的结构体。接口形状与接入计划见 specs/tabular-design.md §6。

```text
example parquet_available() => false
```

## fn tabular_formats() -> List<Text>

这个库现在支持哪些格式。`parquet` **不在里面**，写出来是为了让「未接」在代码里也读得到。

```text
example tabular_formats() => ["csv"]
```

## fn error_text(failure: TabularError) -> Text

把错误渲染成一句给人看的话。库的调用方拿到的永远是 `Result`，没有一个错误需要自己去 match 才知道说了什么。

```text
example error_text(TabularError.NotUtf8(3)) => "第 3 个字节不是合法的 UTF-8"
example error_text(TabularError.UnterminatedQuote(7)) => "第 7 个字节开始的引号没有闭合"
example error_text(TabularError.AfterQuote(9)) => "第 9 个字节：闭引号之后只能跟逗号或行尾"
example error_text(TabularError.RaggedRow(2, 3, 1)) => "第 2 行的列数不齐：表头有 3 列，这一行 1 列"
example error_text(TabularError.NoSuchColumn("amount")) => "没有名叫 amount 的列"
example error_text(TabularError.NotTextColumn("region")) => "列 region 不是文本列"
example error_text(TabularError.NotDecimalColumn("amount")) => "列 amount 不是 Decimal 列（先用 frame_promote_decimal 提升）"
example error_text(TabularError.NotIntColumn("count")) => "列 count 不是 Int 列（先用 frame_promote_int 提升）"
example error_text(TabularError.BadDecimalCell("amount", 5)) => "列 amount 第 5 行不是十进制数"
example error_text(TabularError.BadIntCell("count", 5)) => "列 count 第 5 行不是整数"
example error_text(TabularError.BadFloatCell("ratio", 5)) => "列 ratio 第 5 行不是浮点数"
example error_text(TabularError.LengthMismatch("amount", 3, 2)) => "列 amount 长度不一致：3 与 2"
example error_text(TabularError.ColumnOutOfRange(4, 3)) => "列下标 4 越界（一共 3 列）"
```

## fn error_of_parse(source: Bytes) -> Text

解析并渲染错误；成功给 `ok`。测试与验收都靠它把 `TabularError` 变成一行字。

```text
example error_of_parse(text_bytes("a,b\n1,2\n")) => "ok"
example error_of_parse(text_bytes("\"a")) => "第 0 个字节开始的引号没有闭合"
example error_of_parse(text_bytes("a,b\n1\n")) => "第 1 行的列数不齐：表头有 2 列，这一行 1 列"
```

## enum IoError

NotFound(Text), Denied(Text), Invalid(Text), Other(Text)

## enum TextError

InvalidUtf8(Int)
