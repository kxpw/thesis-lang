# Generic functions and algebraic types

Generic functions use `fn identity<T>(value: T) -> T`. Type arguments can be inferred from arguments or supplied explicitly as `identity::<Text>("hello")`. The explicit `::<...>` syntax is distinct from comparison operators. `T` and `U` are declaration-local type parameters, not names looked up in imported modules.

Generic enums use declarations such as `enum Box<T>` with `Value(value: T)` and `Empty` variants. Type annotations use `Box<Text>`. Explicit constructors use `Box::<Text>.Value("hello")` and `Box::<Text>.Empty`; match patterns retain `Box.Value(value)` and `Box.Empty`. Qualified imports work as `m.Box::<Text>.Value(m.identity::<Text>("hello"))`, and annotations may use `m.Box<Text>`.

The compiler creates concrete function and enum specializations before LLVM emission. It substitutes nested List, Option, Result, function-signature and generic-enum types. Each specialization owns its AST/type state. `Program.decls` uses stable append storage so example expression references remain valid during specialization.

Instances are cached by canonical declaration identity and recursively encoded concrete type arguments. Repeating an inferred and explicit call at the same type reuses a specialization; module aliases do not erase nominal type identity. Same-type recursion reuses its cached signature. Different imported modules' enum types remain distinct even with identical source names and payloads.

Resource guards reject type nesting deeper than 32, oversized type keys and more than 128 distinct specializations in one inference pass. Growing-type recursion is diagnosed rather than compiled indefinitely.

Unbound type parameters, conflicting inference, incorrect type-argument counts, duplicate parameters and invalid free names produce compile diagnostics. Explicit arguments are needed when argument values do not determine a type, such as empty containers or zero-argument generic constructors. Primitive/container type arity is validated even in unused template signatures. Type-independent invalid expressions are rejected without requiring an instance; dependent expressions are checked when instantiated.

Existing Result representation restrictions remain in force. Generic substitution cannot bypass the scalar Result ABI or reinterpret aggregate payloads as machine integers. Enum storage retains the exact LLVM field types and variant field indices rather than byte-punning disparate payloads.

## Traits and iterators together

Typed iterator combinators use this same specialization kernel. Constrained
generic functions can run inside an explicitly typed closure, such as
`map(iter([41]), |x: Int| → measured(x))`. Inferred and explicit calls share
the same cached instance, including calls from imported generic helpers.
The compiler checks user trait obligations before emitting the callback.
Generic enum, Option and List payloads keep their actual LLVM field types;
diagnostic `Ty::llvmName()` strings are not semantic or layout cache keys.
See [traits](traits.md), [iterators](iterators.md), `examples/phase3.ths` and
the `phase3` native CTest target.

Repeated inferTypes calls on the same Program reuse concrete enum specializations
in parameter signatures and implementation targets. The cache is rebuilt from
canonical origins and stored type arguments; constraints and the instance budget
remain checked on each inference pass.

## Extension contract

`TypeParameter { name, constraints }` and declaration `typeParams` represent binders. `Expr.typeArgs` holds explicit syntax. `generics.h/.cpp` supplies strict type-key encoding, canonical identities, type substitution and deterministic specialization names. `generics_impl.inc` implements `Impl::instantiate`, registers concrete signatures and caches them before recursive use.

`inferTypes(program, exhaustive, ConstraintCheck)` invokes constraint checking once for each new instance. The default checker validates declared user traits and concrete implementations; see `cpp/docs/traits.md` for syntax and static dispatch. The existing explicit hook remains available for integrations and hook-only constraints. Declared user trait obligations are enforced even when a hook is supplied.

Dynamic dispatch, generic trait objects, associated types, variadic generics, arbitrary recursive-by-value types and a registry are outside this core. See `cpp/tests/generics.cpp` and `examples/generics.ths` for executable behavior.
