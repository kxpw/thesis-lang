<!-- 由 tools/gen_stdlib_docs.py 生成：examples/lib/cli.ths 的 intent 与 example。不要手改。 -->

# cli

edition 2027

## pub fn has_flag(args: List<Text>, name: Text) -> Bool

参数表里有没有这个标志。

```text
example has_flag(["-v", "a.txt"], "-v") => true
example has_flag(["--verbose", "a.txt"], "verbose") => true
example has_flag(["a.txt"], "-v") => false
```

## pub fn option(args: List<Text>, name: Text) -> Option<Text>

选项的值：`--name=值` 或 `--name 值`；没有这个选项给 None。

```text
example option(["--out=a.txt"], "out") => Some("a.txt")
example option(["--out", "b.txt"], "--out") => Some("b.txt")
```

## pub fn int_option(args: List<Text>, name: Text) -> Option<Int>

选项的整数值；没写或不是数字都给 None。

```text
example int_option(["--count=3"], "count") => Some(3)
example int_option(["--count", "x"], "count") => None
```

## pub fn positionals(args: List<Text>, valued: List<Text>) -> List<Text>

位置参数：去掉选项、也去掉跟在带值选项后面的那个词。

```text
example positionals(["a.txt", "b.txt"], []) => ["a.txt", "b.txt"]
example positionals(["--out", "x", "a.txt"], ["--out"]) => ["a.txt"]
example positionals(["--out=x", "a.txt"], ["--out"]) => ["a.txt"]
```
