# Option, Result and matching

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

There is no `?` operator (removed 2026-11-11, see ROADMAP.md §2.2); writing one is a syntax error that says so. Failure is passed on by an explicit arm. `Result` matches the same way as `Option`, with `Result.Ok(value)` and `Result.Err(error)`; both arms or an `otherwise` are required, each binds exactly one payload, and the payload has the declared type of that branch (a `Bool` success is a `Bool`, an enum error is that enum and can be matched again). An arm body may itself be a `match`, which is how several fallible steps are sequenced:

```text
fn sum(a: Int, b: Int) -> Result<Int, Failure>
  intent "Two steps can fail."
  otherwise → match checked(a)
    Result.Err(e) → Err(e)
    Result.Ok(x) → match checked(b)
      Result.Err(e2) → Err(e2)
      Result.Ok(y) → Ok(x + y)
```

A `Result` whose two branch types are not yet known (a bare `Ok(1)` with no annotation or declared return type) cannot be matched. `Result` values cannot be compared with `==`.

`Result<T, E>` is stored as `{ i8 tag, T, E }`: each branch has its own typed lane, so `T` can be any type (Text, List, Option, an enum with fields, Unit) and `E` can be an enum with fields. `E` must be an enum; `Result<Int, Int>` and `Result<Text, Text>` are rejected with T0402, because an error is a named type. `Ok(x)` or `Err(x)` written where nothing says what the other branch is (for example `let r = Ok(1)` without an annotation) is rejected with T0403. See `examples/result_payloads.ths`.

Option values compare structurally with `==`/`!=`: the active branch and its payload are compared, and a bare `None` takes its payload type from the other operand. Option example output supports Unit, Int, Bool, Text, Path, enum tags, nested Option and List payloads. Lists print on the same line as their enclosing Some. Closure, collection and Result payloads have no Option output format and produce a compile diagnostic when printed or used as example results. They can still be carried as typed payloads where their existing representation is supported.

Global Option constants support None, Some with supported constant payloads, and references to earlier constants. Nonempty global lists and other unsupported constant expressions produce a compile diagnostic; initialize them in a function instead.

`examples/option.ths` covers payload types, None inference, global and nested captures, matching on both `Option` and `Result`, and nested matches.

Constructor spellings are not reserved identifiers. Local parameters and closures named Some, None or none take precedence; a user enum named Option follows ordinary enum resolution. The emitter consumes explicit constructor markers rather than guessing from identifier text. Known List<Option<T>> element types provide context for list_append values (including None) and for the nested Option that list_get returns.
