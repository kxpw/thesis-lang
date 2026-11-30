<!-- 由 tools/gen_stdlib_docs.py 生成：examples/lib/random.ths 的 intent 与 example。不要手改。 -->

# random

edition 2027

## pub fn random_word(ffi: Foreign) -> Result<Int, CryptoError>

一个 0..2^32-1 的随机整数（四个熵字节）。

## pub fn random_below(ffi: Foreign, bound: Int) -> Result<Int, CryptoError>

0..bound-1 之间的均匀整数；bound <= 0 时给 0。

```text
example random_below(fake_foreign(), 0) => Ok(0)
example random_below(fake_foreign(), 1) => Ok(0)
```

## pub fn random_int(ffi: Foreign, low: Int, high: Int) -> Result<Int, CryptoError>

闭区间 [low, high] 上的均匀整数；low > high 时两个交换。

```text
example random_int(fake_foreign(), 5, 5) => Ok(5)
```

## pub fn random_bool(ffi: Foreign) -> Result<Bool, CryptoError>

五成真五成假。
