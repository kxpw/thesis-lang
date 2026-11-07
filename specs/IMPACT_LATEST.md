# Option phase-one impact

## Target
Add a distinct Option<T> type, Some(value), None/none, and exhaustive match for scalar payloads (Int, Bool, Text). Preserve the Result ABI and existing examples.

## Dependents
- ty.h / ty.cpp: identity, display, copy and equality.
- types.cpp: annotations, constructors, contextual None, branch merging, match checks.
- parser.cpp: built-in Some/None patterns; existing Call/Ident/Match AST nodes suffice.
- emit.cpp: tagged Option layout, constructors, matching, example rendering.
- format.cpp: example expected-value rendering.
- tests/unit.cpp and examples/option.ths: static diagnostics, IR verification, execution.

## Affected stories
No release-plan or epic capsules exist. The user explicitly authorizes this bounded vertical slice if the full propagation feature exceeds one round.

## Test coverage
Existing Result, enum match, CLI and diagnostic golden tests remain regression gates. Add positive and negative Option tests plus executable examples.

## Risk: High
Shared type and emission paths change; use an independent Option kind and layout rather than modifying Result.

## Scope ceiling
Option payloads are Int, Bool or Text in this slice. Option/Result postfix ? propagation, aggregate Option payloads and nested contextual inference remain follow-up work. No token-only claim of propagation support.
