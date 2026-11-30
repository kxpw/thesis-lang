<!-- 由 tools/gen_stdlib_docs.py 生成：examples/lib/codec.ths 的 intent 与 example。不要手改。 -->

# codec

edition 2027

## pub fn hex_encode(data: Bytes) -> Text

字节 → 小写十六进制。空字节给空串。

```text
example hex_encode(text_bytes("Hi")) => "4869"
example hex_encode(text_bytes("")) => ""
```

## pub fn hex_decode(text: Text) -> Option<Bytes>

小写或大写十六进制 → 字节。奇数个字符或非十六进制字符给 None。

```text
example hex_decode("abc") => None
example hex_decode("zz") => None
```

## pub fn base64_encode(data: Bytes) -> Text

字节 → 标准 base64（带 = 补位）。

```text
example base64_encode(text_bytes("")) => ""
example base64_encode(text_bytes("f")) => "Zg=="
example base64_encode(text_bytes("fo")) => "Zm8="
example base64_encode(text_bytes("foo")) => "Zm9v"
```

## pub fn base64_decode(text: Text) -> Option<Bytes>

标准 base64 → 字节。长度不是 4 的倍数、字符非法或补位不对都给 None。

```text
example base64_decode("Zm9") => None
example base64_decode("Zm9v!") => None
example base64_decode("Zg=") => None
```
