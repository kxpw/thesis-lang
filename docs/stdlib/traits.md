<!-- 由 tools/gen_stdlib_docs.py 生成：examples/traits.ths 的 intent 与 example。不要手改。 -->

# traits

edition 2027

## enum Reading

Value(Int)

## fn measured<T: Measure>(value: T) -> Int

Call the implementation selected for T.

## fn combined() -> Int

Exercise static dispatch for integers and a user enum.

```text
example combined() => 42
```

## fn main(out: Console) -> Unit

Display the static dispatch result.
