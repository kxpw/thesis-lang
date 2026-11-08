# Phase 3: enum and branch declaration obligations

Status: confirmed round 1/2 findings repaired and clean-build verified; independent round 3 passed both reviewers.
Baseline: efde0df (current HEAD 11f2ad3 adds README only).
Scope: independent integration clone; no main workspace writes or push before review passes.

## Confirmed findings

1. Reviewer B: Box<U: M>.Value constructed as Box::<T>.Value(x) is accepted in an unused fn missing<T>. Concrete Int execution and T: M controls pass; concrete Bool rejects. The symbolic enum constructor path returns its type without checking declared enum bounds.
2. Reviewer A: M.measure(when false -> 0 otherwise -> x) is accepted in fn scoped<T>, both unused and executed with Int. Reversing branch order rejects. The symbolic visitor chooses the first branch and loses later dependent types.
3. Reviewer B round 2: list_append([0], x), list_get([0], 1, x), and adjacent mutable-read fallbacks discard a later dependent type when the original container is concrete. Four paired regressions reproduced missing-bound acceptance before repair.

Evidence: F:/thesis-review-B-efde0df-vagirgom/REVIEW-B.md and F:/thesis-review-A-efde0df-08newknh/REVIEW-A.md.

## Ordered repair and verification

1. Add native CLI regressions: unused negative and bounded execution, enum constructors plus nested annotations; branch ordering, generic forwarding and nested containers. Demonstrate failures against unchanged compiler and commit tests separately.
2. Check symbolic enum type-parameter constraints without concrete specialization. Traverse declared type positions, including function parameters/returns, locals, closure parameters and explicit call arguments. Preserve existing concrete constraint and ABI checks.
3. Preserve all dependent alternatives across conditional/match/list results, not one arbitrarily selected branch. Keep concrete specialization responsible for final compatibility. Add both-bound controls so one dependent parameter cannot hide another.
4. Run focused tests and original reviewer fixtures. Clean MSVC/LLVM build, all CTest targets and 115 examples. Self-audit then repeat independent blind review (round 2).
5. Only after dual pass, fast-forward the clean main feature branch and rebuild/test in that checkout. No remote push or protected-main merge.

## Acceptance

Each unused unbounded generic rejects with requires trait bound. Corresponding bounded programs execute correctly. Branch order does not affect obligations. Concrete receivers do not acquire unrelated bounds. Runtime ABI, fallback indexing and supported-scope boundaries remain unchanged.

## Repair evidence

Test commits: a97ee9e (initial branch/enum matrix) and 4563966 (corrected fixture, unused/concrete controls and append/fallback alternatives). One proposed local-match fixture was malformed and removed; it is not counted as a compiler defect or successful regression.

The declaration visitor now retains distinct alternatives through conditional/list/match result types and generic bindings. Identically shaped containers merge recursively; internal alternatives never become runtime types. requireBound checks every alternative. Generic enum constraints are traversed in constructor type arguments and nested parameter, return, closure and local annotations. Appended and fallback values are merged with existing container element types. Concrete specialization still checks actual compatibility and ABI.

Clean MSVC/LLVM23.1.5 build: 47 steps, exit 0, 25.43 seconds, no compiler/link/CMake errors. Full CTest inventory was run in three disjoint groups to fit tool time limits: 2/2, 5/5 and 2/2, totaling 9/9 with no exclusions. Counts: phase3 131; iterators 45; generics 65; modules 69; unit 97; formatter 6069 across 25 files; golden 28; CLI and collection runtime pass. All 115 examples pass and native phase3 run prints 42. Logs: F:/thesis-phase3-final-review/round3 and round3-clean-build.log.

Self-review: no new dependency, external IO, authentication or secret changes. Only declaration-local TypeRef propagation changed; AST/Ty layout, LLVM emission and runtime collection ABI are untouched. Existing type-key guards bound merged keys; existing concrete checker owns final type compatibility. git diff --check passes. Independent round 3 passed: A verified 49 usable checks (26 negatives, 23 native controls), B verified 41 (21 negatives, 20 native controls), each 100% with no confirmed must-fix findings. Parent parsed the raw evidence and excluded malformed/unsupported probes. See specs/verifications/PHASE3-FINAL-REVIEW.md. Main-workspace integration may now proceed locally; no remote push.
