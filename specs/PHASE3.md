# Phase 3 execution contract

## Audit repair status

The independent audit of `2bf48c89ad463e46b58e486b438181af636eb234`
was NOT READY and supersedes the earlier completion claim below. Its seven
confirmed findings were addressed in this independent clone at `67665a3`,
but independent review found B3 still bypassable through `list_append`.
The collection follow-up reached 98 phase3 regressions. Subsequent independent
review confirmed two more declaration gaps: conditional branch order and
constrained generic enum construction/annotations. Round 2 found appended
and fallback values could still lose their dependent alternatives. These
findings are now covered by 131 phase3 regressions and repaired together.
The final clean MSVC/LLVM 23.1.5 build passes all nine CTest targets and all
115 examples. Independent round 3 passed both reviewers: A completed 49 valid
measured checks and B completed 41, with no confirmed must-fix findings.
See `specs/verifications/PHASE3-FINAL-REVIEW.md`,
`specs/verifications/PHASE3-AUDIT-FIXES.md` and
`specs/bugs/BUG-PHASE3-SYMBOLIC-OBLIGATIONS.md` for evidence and limits.
Local feature branch `feat/restore-llvm-emitter` has fast-forwarded to the
reviewed history at `8429cb5`. The main checkout's own clean build, all nine
CTest targets and 115 examples pass. Remote push remains excluded. Dynamic traits, generic/blanket impls,
lazy iteration, Map/Graph iteration and the documented allocation/performance
limits remain outside the delivered scope. Earlier status is retained as
history, not as evidence that the audited commit was ready.

## Current integration override

The original contract below is retained as planning history. For this run,
the authoritative common baseline is
`49f58761a369bc771d97f9b5a2165f9803c69b4d`, already verified with LLVM 23.1.5.
All integration changes and commits belong only to the independent clone
`/mnt/f/thesis-phase3-integration-verified` on
`feat/phase3-integration-verified`. The earlier worktree instructions and
older baseline below are superseded. This isolation rule governed
implementation and review. After the completed dual review, the main
workspace's clean feature branch received a fast-forward-only local
integration and passed its own clean build/test validation. No worktree metadata
operations, remote push or protected-main merge are allowed.

Fetch the actual traits and iterators branches from their independent clones.
Inspect and cherry-pick only feature commits after the common baseline,
traits first, then iterators. Keep this previously uncommitted plan in the
integration commit. Verify with this clone's own native binaries, including
constrained generic calls in iterator callbacks, nested generic enum/Option/List
storage, alias imports, private helpers/defaults, shared specialization caching,
bounded growth and ABI rejection.


Baseline: 2160b436cbd1a96abca2004a80fd46d49b51a04a. Main worktree is clean and must remain unchanged during background implementation. No automatic push or main merge.

## Scope

1. User-defined generic functions with inference and explicit type arguments, recursive substitution and deterministic monomorphization.
2. Generic user-defined algebraic types with construction, signatures, match, nested containers and module imports.
3. Static type constraints and one coherent trait/interface mechanism with implementation validation and dispatch. Do not build both Rust traits and Go interfaces.
4. A coherent uniform collection API over the existing supported containers, without replacing fallback indexing semantics or weakening runtime ABI checks.
5. Typed iterator/combinator operations: iter, next, map, filter, fold and collect, with documented evaluation/state semantics.

## Blast radius — Risk: High

- Shared structures: ast.h TypeRef/FnDecl/EnumDecl/Expr/Decl, ty.h, Typed, imports resolver, checker, parser, types, emitter and constant lowering.
- Entry points: check/test/run/build/emit and source formatter round-trip.
- Generic functions and types share one owner. Traits and iterators begin implementation only after that owner produces a tested commit.
- Isolation: four fixed Linux-created Git worktrees on F:, no automatic temporary worktrees, no Git metadata changes or cleanup by subagents.

## Verification requirements

Preserve baseline 97 unit tests, 58 module regressions, 5012 formatter checks, 28 golden snapshots, CLI/runtime and 103 examples. Add native regression tests for every new feature, negative constraints, conflicting impls, nested specializations and import identities.

Check recursive specialization growth and unknown type variables; use bounded compiler resource limits. Never reinterpret Text/aggregate payload as numeric runtime storage. Lazy iterators must not retain expired stack closure environments.

Use LLVM 23.1.5 and Windows MSVC via cmd.exe/build.cmd from each fixed worktree. Outputs are cpp/build/bin. Build logs must be checked for FAILED/compiler/link errors as well as exit status. Use a unique TEMP for each build. Full integration requires a clean rebuild, CTest, examples and independent adversarial review.

## Ordered tasks

- Parallel wave A: generic core implementation; independent coverage/ABI risk contract.
- Parallel wave B: static constraints/traits; uniform collection/iterator/combinator implementation, both from the verified generic core.
- Integration: select actual commits in the fixed integration worktree, resolve shared-file conflicts without losing behavior, test cross-feature examples and perform a fresh independent review.
- Incomplete work remains explicitly incomplete and is not silently substituted with hardcoded Int-only functions or prose.

## Integration status

All five scope items are implemented within the documented Phase 3 static
trait and eager iterator scope. The verified common baseline supplies generic
functions/types and collection primitives. This clone fetched and inspected
the real traits branch ending at
`d7f0c2532c40acf3b53b0c3f73834cbbbff4f35f` and iterator branch ending at
`d2da806489bc40b4a25ff4956cf8ca16c1e070b3`. Ten traits commits and two iterator
commits after the common baseline were cherry-picked, in that order. No merge
of differing parent histories or whole-file conflict overrides was used.

Integration fixed two observed regressions: a user generic named `next` was
incorrectly rejected by iterator library injection, and combinators used only
in impl methods were not injected. The new native `phase3` CTest target first
reproduced both failures, then passed after the fixes. Library dependencies
now use isolated internal helpers on collisions, without replacing user
declarations. Removed the unused payload cache and Result cache keyed by
`Ty::llvmName()`; LLVM uniques storage from exact field types.

The native integration suite has 23 cases covering constrained callbacks,
generic enum/Option/List payloads, module aliases and selective imports,
private helpers/defaults, Option `?`, cached specialization and repeated
inference, the 128-instance budget and growing-type rejection, forward trait
declarations, same-name user generics, eager capture lifetime and ABI errors.
`Program.decls` remains a deque. No new monomorphization engine was introduced.

Verification and review evidence is recorded in
`specs/verifications/PHASE3-INTEGRATION.md`. The complete suite is CTest 9/9,
97 unit, 65 generic, 45 iterator, 23 integration, 69 module, 6069 formatter
checks, 28 golden snapshots, CLI and collection runtime; all 25 example files
contain 115 passing examples. The LLVM 23.1.5 clean build and diff checks pass.

Known scope limits remain explicit: static traits only; no trait objects,
associated types, generic traits or blanket/generic impls. Iterator evaluation
is eager and shallow, aliases share a cursor, and only `next` advances it.
Map/Graph iteration, Unit/closure payloads and iterator output are rejected.
Mutable collections retain Int/Bool/Text storage; map/filter retain quadratic
immutable-list copying and process-lifetime allocation. Named generic
functions are called inside typed closures, not passed as first-class values.
No required integration item is left unimplemented within these boundaries.

## Non-goals

Dynamic trait objects, full Rust ownership, Go goroutines, async runtime, remote registry, IDE tooling and JIT re-enablement are not part of Phase 3.
