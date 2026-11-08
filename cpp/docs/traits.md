# Static traits and generic constraints

A trait declares method signatures. A concrete `impl` supplies their bodies.
Generic instantiation verifies each declared bound and selects an ordinary
function call for the concrete receiver. No runtime method table is created.

## Syntax

```ths
trait Measure
  fn measure(self: Self) -> Int

impl Measure for Int
  fn measure(self: Int) -> Int
    intent "Return the integer unchanged."
    otherwise → self

fn measured<T: Measure>(value: T) -> Int
  intent "Call the implementation for T."
  otherwise → Measure.measure(value)
```

Use `Trait.method(receiver, arguments...)` for calls. The first signature
parameter must have type `Self`. In an impl signature, replace `Self` with
the concrete target type. Parameter names need not match. Every method must
state its return type; use `Unit` for no value. Impl bodies follow the existing
function rules, including `intent` and a final `otherwise`. Method examples
use the bare method name, for example `example measure(41) => 41`; the
normal CLI test command resolves and executes them for that implementation.

Use `T: First + Second` to require several traits. Bounds work on both
functions and generic enums. Inferred and explicit type arguments use the
same checks. A dependent method call on a generic parameter requires its
trait bound. Missing methods, extra methods, duplicate methods, mismatched
parameter counts or types, mismatched return types, and unsatisfied bounds
are frontend errors. A missing method name or wrong argument count is
rejected even in an unused generic body. Other dependent expression errors
are checked when the body is instantiated, as in the generic core.

Dependent trait calls must be justified by the generic declaration, including
calls in closures, loop and match scopes, defaults, and intermediate generic
return values. Every dependent alternative in a conditional, list, appended
value or fallback must carry the declared bound, regardless of branch order.
Constrained generic enum construction and nested type annotations must also
justify their dependent type arguments. A concrete implementation at one call
site does not supply an undeclared bound. Self substitution also supports Iterator<Self>; the concrete
substitution still passes the normal payload and ABI checks. Implementation
examples use the same Iterator output restriction as ordinary functions.

## Concrete implementations

Targets can be non-Unit primitive types or user enum types, including concrete
generic enum types such as `Box<Int>`. Enum implementations can use `match`
to extract payloads. `Self` can occur inside signature types, for example
`Option<Self>`; substitution must still pass the existing type and ABI
checks. `Result` retains its existing scalar payload restrictions and its
existing `?` restrictions. Option representation and propagation are unchanged.

There is at most one implementation for each nominal trait and concrete
target pair in the loaded program. Repeated imports of one module share
that implementation. Duplicate implementations, including duplicates written
through different aliases, are rejected. Implementation declaration order
does not affect constraint resolution.

## Modules and visibility

`pub trait Measure` exports the trait under the existing explicit-export
rules. Import aliases work in bounds, impl headers, and static method calls:
`T: m.Measure`, `impl m.Measure for Local`, and `m.Measure.measure(value)`.
A private trait cannot be named through an import alias. Modules with
same-spelled traits or enums retain distinct nominal identities.

An impl is not an independently selectable exported symbol. Loading its
defining module registers it, including when a selective import brings in
only a generic function or enum that needs it. An external module may
implement an exported trait for a concrete type. Coherence is checked over
the complete loaded module graph.

## Integration contract and limits

The generic core API remains `TypeParameter { name, constraints }` and
`inferTypes(program, exhaustive, ConstraintCheck)`. The default checker now
uses the user trait registry; there is no builtin trait whitelist. Existing
explicit `ConstraintCheck` integrations remain supported. Declared user
trait obligations cannot be bypassed by a supplied checker. Static method
selection rewrites a typed call to a normal concrete function declaration,
which the current emitter compiles without a second monomorphization engine.

The existing specialization cache, 128-specialization limit, type-depth
limit of 32, and type-key size guards remain in force. Same-specialization
recursion reuses the cache; expanding recursive instantiation is bounded.

Dynamic trait objects (`dyn Trait` or using a trait as a value type),
associated types, generic traits, blanket/generic impls, generic methods,
method defaults, inheritance, and dynamic Go-style interfaces are unsupported.
Dynamic objects, associated types, and generic traits/impls have explicit
frontend rejection. Use concrete implementations and static calls.

## Verification

From `cpp`, after building this checkout with LLVM 23:

```text
build/bin/generic_tests.exe <absolute-path-to-this-checkout>/cpp/build/bin/thesis.exe
build/bin/module_tests.exe <absolute-path-to-this-checkout>/cpp/build/bin/thesis.exe
build/bin/thesis.exe test ../examples/traits.ths
ctest --test-dir build --output-on-failure
```

Constrained generic functions also work inside typed iterator callbacks, for
example `map(iter([41]), |x: Int| → measured(x))`. Concrete generic enum
implementations retain their nominal identity and exact nested Option/List
storage through these pipelines. Callbacks run eagerly; returned snapshots
retain values rather than a producer stack environment. Module aliases,
private helpers and default arguments use the same generic/trait checks.
See [iterators](iterators.md), `examples/phase3.ths` and the `phase3` CTest
target for the integrated contract.

See `cpp/tests/generics.cpp`, `cpp/tests/modules.cpp`, and
`examples/traits.ths` for executable positive and negative cases.
