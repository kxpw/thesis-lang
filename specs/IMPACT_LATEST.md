# Collections implementation impact

## Target
Add language-visible Map<K,V>, Set<T>, Stack<T>, Queue<T>, Deque<T>, LinkedList<T>, Tree<T>, Graph<T>; complete basic List<T> operations.

## Dependents
- ty.h / ty.cpp: type identity, display, copy and equality.
- types.cpp: annotation resolution and builtin signatures.
- emit.cpp: LLVM representation and builtin calls.
- toolchain.cpp: link the collection runtime into generated executables.
- tests/unit.cpp, tests/cli.cpp and examples: inference, diagnostics and execution.

## Affected stories
No existing specs, release plan, conventions or Git repository found in this workspace.

## Test coverage
Existing List inference tests and example comparison cover construction only. Add executable examples for each collection, empty/missing operations and type rejection tests.

## Risk: High
Shared frontend/backend types and the generated-program link contract change. Preserve the existing List ABI and verify all existing tests.

## Implementation plan
1. Keep List's existing representation; add safe, immutable basic operations.
2. Add distinct mutable collection types with Int/Bool/Text keys and elements, using the C++ standard library runtime, not hand-written hashes or balancing.
3. Expose prefixed builtin constructors/operations; use explicit fallback values for empty reads.
4. Define Tree as an ordered unique-value tree; Graph as a directed unweighted graph with explicit vertices.
5. Add language examples, negative tests and API documentation; rebuild and run the full suite.
