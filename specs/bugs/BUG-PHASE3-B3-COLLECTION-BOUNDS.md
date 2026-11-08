# B3: preserve trait obligations through list_append

Status: collection-intermediate repair verified locally; completed independent sign-off remains pending.
Scope: independent clone thesis-phase3-integration-verified only.

## Defect

An unused generic declaration can call M.measure(list_get(list_append([x], x), 0, x)) without declaring T: M. The symbolic declaration visitor loses the return type of list_append and skips the trait obligation. The same loss reaches closures, loops, matches and defaults.

## Repair plan

1. Extend the existing CLI regression matrix with direct and nested append results, generic forwarding, closure/loop/match scopes and default expressions. Include unused unbounded declarations and bounded native execution controls. Run the new tests against the unchanged compiler and record failures.
2. Preserve the existing List<T> symbolic return type through list_append without changing runtime semantics, fallback indexing, specialization or ABI. Inspect adjacent builtin propagation for the same loss.
3. Rebuild and run the phase3 regression target. Perform a clean MSVC/LLVM build, all CTest targets and all examples. Rerun the independent review fixtures and update the audit record with measured results.

## Acceptance

Unbounded declarations are rejected with requires trait bound, even without callers. Corresponding T: M programs execute correctly. Concrete receivers do not acquire unrelated bounds. No push or main-workspace integration is part of this repair.

## Resolution

Confirmed root cause: symbolic declaration checking omitted list_append and mutable builtin return types and inspected only the first list literal element. The repair preserves List<T>, empty-list fallback/append inference, and mutable constructor/read types through existing CollectionBuiltin metadata. It leaves runtime collection semantics and ABI unchanged.

Test-only commits: d38572b and 65fde98. Regression evidence: append matrix 78 cases/10 failures before repair; nested-list matrix 82 cases/1 failure before its repair; mutable-read matrix 98 cases/7 failures before its repair. Final target: 98 cases/0 failures. The six original reviewer fixtures reject with the expected diagnostic.

Final verification on November 8, 2026: deleted only this clone's cpp/build, rebuilt all 47 steps with MSVC + LLVM 23.1.5 in 38.37 seconds, no build errors. CTest 9/9 in 119.56 seconds; 115 examples across 25 files pass; native phase3 example prints 42. git diff --check passes. Evidence: specs/verifications/PHASE3-AUDIT-FIXES.md and F:/thesis-phase3-b3-verify-tmp.

Two independent review attempts ended with upstream rejection/rate limits, not a completed verdict. The main workspace and remote remain untouched. This verification covers the reproduced collection-intermediate defects and their regressions; it is not an unrestricted language correctness claim.
