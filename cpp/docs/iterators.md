# Typed snapshot iterators

`iter(collection)` creates an eager, shallow snapshot with type `Iterator<T>`.
The supported entry types are `List<T>`, `Set<T>`, `Stack<T>`, `Queue<T>`,
`Deque<T>`, `LinkedList<T>` and `Tree<T>`. `Map` and `Graph` produce a frontend
diagnostic: no key/value or graph traversal contract is defined yet.

```thesis
let selected = filter(iter([1, 2, 3]), |x: Int| → x < 3)
let words = map(selected, |x: Int| → when x == 1 → "a" otherwise → "b")
let result = fold(words, "", |acc: Text, word: Text| → acc + word)
```

| Operation | Signature | Effect |
| --- | --- | --- |
| `iter` | supported collection of `T` → `Iterator<T>` | Copy membership into a new snapshot with cursor zero. |
| `next<T>` | `Iterator<T>` → `Option<T>` | Return the current item and advance the shared cursor; empty/exhausted returns `None` repeatedly. |
| `map<T, U>` | `(Iterator<T>, Fn<T> -> U)` → `Iterator<U>` | Evaluate the callback once per remaining item, in order, and snapshot the results. |
| `filter<T>` | `(Iterator<T>, Fn<T> -> Bool)` → `Iterator<T>` | Keep matching remaining items in their original order. |
| `fold<T, A>` | `(Iterator<T>, A, Fn<A, T> -> A)` → `A` | Fold remaining items left to right; return the initial accumulator for an empty snapshot. |
| `collect<T>` | `Iterator<T>` → `List<T>` | Return an immutable view of the remaining snapshot. |

`next` is the only operation that advances an existing cursor. Assignment,
argument passing and return copy an iterator handle: all copies share that
cursor. `collect` can be repeated without consuming anything. `map`, `filter`
and `fold` also leave the input cursor unchanged. Their snapshot bounds are
fixed at entry, even if a callback calls `next` on an alias. A new `iter` call
creates independent state. Use `len(collect(it))` for the remaining length;
`len(it)` is rejected rather than passed to the mutable-collection runtime.

These iterators are **eager**, not lazy. The input expression and closure
expression are evaluated once, from left to right, before a combinator runs.
All callbacks finish before that call returns, including captured closures.
No callback environment is stored in iterator state. Empty inputs still
evaluate argument expressions, but do not invoke callbacks.

Lists retain list order. Queue, Deque and LinkedList use front-to-back storage
order. Stack uses indexed storage order (bottom to top), not pop order.
Set and Tree use their existing ascending value order (false before true;
Text follows the runtime string ordering). Mutating the source collection
after `iter` does not change snapshot membership or order. A snapshot copies
values shallowly: a mutable collection nested inside a List remains a shared
handle; this is not a deep clone of its contents.

Lists support concrete Bool/Text/Int/Path values and nested List, Option and
enum payloads using their actual LLVM layouts. Existing Result restrictions
still apply; this feature does not widen the Result ABI. Mutable collections
retain their existing scalar Int/Bool/Text ABI. Their integer slots are never
interpreted as aggregate values. Unit and closure-valued elements, including
closures nested in lists, options or enums, are rejected in the frontend.
This prevents a snapshot from retaining a stack closure environment.

An empty List needs an explicit element type before `iter`, for example
`let xs: List<Bool> = []`. `iter([])` cannot infer an element type. Callback
parameter types must match `T`, filter must return Bool, and fold's callback
must return exactly its accumulator type `A`. Unsupported inputs fail before
LLVM emission. `for` continues to accept Lists; use `for x in collect(it)`.
Iterator values have no new output format; inspect them through collect, next
and match. Existing `list_get` fallback evaluation, `len(List)` and immutable
`list_append` semantics are unchanged.

`next`, `collect`, `map`, `filter` and `fold` are ordinary generic declarations
in `src/thesis/iterators.h`, parsed on demand and specialized by the existing
`generics_impl.inc` kernel. They share its cache, canonical type identities,
constraint-check hook and instance/depth limits. `iter` and the internal
`_iterator_next`/`_iterator_collect` operations are typed compiler primitives.
User declarations keep their names when they overlap a combinator name.
The compiler gives the corresponding library helper an internal name and
rewrites library dependencies to that helper. A user `next` or `collect`
cannot replace the operation called inside `map`, `filter` or `fold`.
Combinators work inside impl bodies and examples, ordinary functions,
default arguments and modules. Module aliases can pass and return
`Iterator<T>` through constrained generic functions. A callback can call a
constrained generic, for example `|x: Int| → measured(x)`. Named functions
are not first-class values; wrap a generic call in an explicitly typed closure.
See [static traits](traits.md) and `examples/phase3.ths` for the integrated API.
No remote packages, concurrency or automatic JIT mode are added.

Standard combinator references in imported modules keep their library identity
even when the entry module declares a same-spelled function. Callbacks may
return an enum constructor directly; signature compatibility retains nominal
enum identity through nested function and Iterator types. Iterator payload
annotations are checked again after forward enum fields have been registered,
so declaration order cannot admit closure-bearing elements.

The implementation favors a small correctness-first slice: each `iter` copies
its input; map/filter currently build Lists with immutable `list_append` and
therefore take quadratic copying time. Snapshot buffers and cursor records
use the existing process-lifetime allocation arena. A future builder can make
map/filter linear without changing these semantics; streaming requires a
separate closure-lifetime design.

See `examples/iterators.ths` and the independent `iterator_tests` CTest target.
Run from `cpp`: `build/bin/iterator_tests.exe build/bin/thesis.exe` and
`build/bin/thesis.exe test ../examples/iterators.ths`.
