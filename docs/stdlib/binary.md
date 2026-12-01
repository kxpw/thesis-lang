<!-- 由 tools/gen_stdlib_docs.py 生成：examples/lib/binary.ths 的 intent 与 example。不要手改。 -->

# binary

edition 2027

## pub fn read_u16_be(bytes: Bytes, at: Int) -> Option<Int>

两个字节的大端整数。

```text
example read_u16_be(text_bytes("AB"), 0) => Some(16706)
example read_u16_be(text_bytes("A"), 0) => None
example read_u16_be(write_u16_be(258), 0) => Some(258)
```

## pub fn read_u16_le(bytes: Bytes, at: Int) -> Option<Int>

两个字节的小端整数。

```text
example read_u16_le(text_bytes("AB"), 0) => Some(16961)
example read_u16_le(write_u16_le(258), 0) => Some(258)
```

## pub fn read_u32_be(bytes: Bytes, at: Int) -> Option<Int>

四个字节的大端整数。

```text
example read_u32_be(text_bytes("ABCD"), 0) => Some(1094861636)
example read_u32_be(write_u32_be(258), 0) => Some(258)
```

## pub fn read_u32_le(bytes: Bytes, at: Int) -> Option<Int>

四个字节的小端整数。

```text
example read_u32_le(text_bytes("ABCD"), 0) => Some(1145258561)
example read_u32_le(write_u32_le(258), 0) => Some(258)
```

## pub fn write_u16_be(value: Int) -> Bytes

两个字节的大端写法。

## pub fn write_u16_le(value: Int) -> Bytes

两个字节的小端写法。

## pub fn write_u32_be(value: Int) -> Bytes

四个字节的大端写法。

## pub fn write_u32_le(value: Int) -> Bytes

四个字节的小端写法。
