# Option and failure propagation

`Option<T>` stores an explicit presence tag and a payload of type `T`. `Some(value)` and `Option.Some(value)` accept expressions, parameters and aggregate values. `none`, `None`, `None()` and `Option.None` construct an absent value.

None obtains its payload type from a parameter, return type, binding annotation or another branch. A standalone `let value = None` has insufficient type information and produces a compile diagnostic.

```text
fn keep(n: Int) -> Option<Int>
  intent "Keep positive inputs."
  when n > 0 → Some(n)
  otherwise → None

fn read(value: Option<Int>) -> Int
  intent "Use zero when the value is absent."
  otherwise → match value
    Option.Some(n) → n
    Option.None → 0
```

Match requires both patterns or an `otherwise` arm. Some binds one payload; None binds none. Missing, duplicate, foreign and incorrectly bound patterns produce compile diagnostics.

`value?` evaluates its operand once. Success yields the payload. Failure immediately returns from the nearest function or closure, so later operands and statements do not run. Option propagation requires an Option return type; its payload can differ from the operand's payload. Result propagation requires a Result return type with a compatible error type. A closure has its own propagation boundary and capture types.

The existing Result ABI is preserved. Tagged Results support Int, Bool and enums without fields. `Result<Text, Text>` retains its existing untagged representation. Because `Result<T, T>` has no tag, `?` rejects it with a compile diagnostic; it cannot recover the discarded constructor identity. Explicit aggregate Result signatures are rejected rather than truncated into the existing value slot. Use Option for typed aggregate payloads.

Option equality is not implemented; use match. Option example output supports Unit, Int, Bool, Text, Path, enum tags, nested Option and List payloads. Lists print on the same line as their enclosing Some. Closure, collection and Result payloads have no Option output format and produce a compile diagnostic when printed or used as example results. They can still be carried as typed payloads where their existing representation is supported.

Global Option constants support None, Some with supported constant payloads, and references to earlier constants. Nonempty global lists and other unsupported constant expressions produce a compile diagnostic; initialize them in a function instead.

`examples/option.ths` covers payload types, None inference, global and nested captures, both propagation families, nested expressions and skipped effects.

Constructor spellings are not reserved identifiers. Local parameters and closures named Some, None or none take precedence; a user enum named Option follows ordinary enum resolution. The emitter consumes explicit constructor markers rather than guessing from identifier text. Known List<Option<T>> element types provide context for list_get fallbacks and list_append values, including None.
