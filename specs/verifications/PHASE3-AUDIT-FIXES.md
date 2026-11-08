# Phase 3 audit fixes

This report supersedes the readiness conclusions in PHASE3-INTEGRATION.md
and the earlier integration status in PHASE3.md. The independent audit of
`2bf48c89ad463e46b58e486b438181af636eb234` was NOT READY. Seven
reported defects were addressed in the writable independent clone
`/mnt/f/thesis-phase3-integration-verified`, branch
`feat/phase3-integration-verified`. The starting commit and working tree were
verified: exact audited commit, clean tree, ordinary clone with its own .git.

No source or Git operation targeted the main repository or the audit clone.
The audit fixtures were read and executed using this integration clone's own
compiler. No remote configuration changes, pushes, worktrees, dependency
installation, automatic JIT enablement, or other directory cleanup occurred.

## B3 follow-up review

Independent review of `67665a3` rejected the previous B3 completion claim.
The original scope traversal fix did not propagate `list_append` return types.
Consequently `M.measure(list_get(list_append([x], x), 0, x))` still accepted
an unbounded `T`, including in unused declarations, closures, loops, matches
and default expressions. The final paragraph's earlier claim that no repair
remained open was incorrect for that commit.

Test-only commit `d38572b` added 19 CLI regression cases. Against the unchanged
compiler, the 78-case phase3 target failed 10 missing-bound rejections;
bounded native controls passed. The repair preserves the symbolic `List<T>`
return of `list_append`, obtains its element from the appended value for an
empty input, and uses the existing `list_get` fallback type when needed.
Further paired empty-list/fallback cases and a concrete closure control
cover empty input inference without inventing a bound for concrete values.
An adjacent sweep then reproduced another loss for `[[], [x]]` in nested
loops (82 cases, one failure before repair). List literals now take the
first available symbolic element type rather than only inspecting index 0.
The sweep also reproduced seven missing-bound failures through mutable
collection reads (98 cases before repair). Existing `CollectionBuiltin`
metadata now supplies constructor argument types and read result types,
including Map's value type, without duplicating the builtin name table.
All 98 phase3 cases pass. Test-only follow-up commit: `65fde98`.
This changes declaration checking only; runtime fallback indexing and ABI
remain unchanged.

Follow-up verification with the repaired source:

- Deleted only this clone's `cpp/build` again after the complete repair;
  MSVC Release + LLVM 23.1.5 rebuilt all 47 steps in 38.37 seconds, exit 0,
  with no compiler/link/CMake errors. LLVM header warnings remain.
- Final-source verbose CTest: 9/9, exit 0, 119.56 seconds. Counts:
  phase3 98, iterator 45, generic 65, module 69, unit 97, formatter 6069
  checks across 25 corpus files, golden 28; CLI and collection runtime pass.
  All targets came from the final clean build.
- All 25 example files exited 0, totaling 115 passing examples. Native
  `run examples/phase3.ths` exited 0 and printed 42.
- All six original B3 review fixtures now exit 1 during check with
  `dependent method requires trait bound: T: M`, including unused, closure,
  loop, match and both default forms. Captured in `original-repro-results.json`.
- Logs: `F:/thesis-phase3-b3-verify-tmp/clean-build-final.log`, `ctest.log`,
  `mutable-green.log`, `verify-result.json` and per-example logs.

Two independent follow-up reviewer runs were interrupted by upstream
rejection/rate limits. The second reported that the original append/get
reproductions now reject, but neither completed an independent sign-off.
The adjacent sweep above was performed by the implementing agent.
The following original verification section is historical evidence for
`67665a3`, not proof that its B3 fix was complete.

## Independent rounds 1 and 2 follow-up

Completed blind round 1 reviews rejected the remaining declaration checker:
reviewer A confirmed conditional branch order hides a later dependent `T`;
reviewer B confirmed constrained generic enum construction ignores missing
caller bounds. Nested enum type annotations were covered in the repair.
Round 2 reviewer B confirmed concrete container types still hid dependent
append/fallback values. These are confirmed compiler defects with supported
bounded native controls, not the earlier reviewer service interruptions.

Repairs retain declaration-local symbolic alternatives through branch/list
results and generic bindings, require every alternative's bounds, recursively
validate constrained enum type positions, and merge append/fallback types.
No runtime type representation or specialization engine was replaced.
See `specs/bugs/BUG-PHASE3-SYMBOLIC-OBLIGATIONS.md` for the exact plan,
fixture correction and red/green evidence.

Final repaired-source verification: clean MSVC/LLVM23.1.5 build, 47 steps,
25.43 seconds, exit 0 and no compiler/link/CMake error markers. All nine
CTest targets pass in three disjoint runs (2 + 5 + 2), with 131 phase3,
45 iterator, 65 generic, 69 module, 97 unit, 6069 formatter and 28 golden
checks; CLI/runtime pass. All 115 examples pass and phase3 run prints 42.
Logs: `F:/thesis-phase3-final-review/round3` and `round3-clean-build.log`.
Independent round 3 passed both reviewers: A 49 valid measured checks,
B 41, each 100% with zero confirmed must-fix findings. Raw evidence was
parsed by the parent; malformed/unsupported inputs were excluded. See
`PHASE3-FINAL-REVIEW.md`. Local feature-branch integration may proceed;
no remote push or protected-main merge is authorized.

## Reproduce and isolate

The original B1 through B6 inputs were run before changes with this clone's
`cpp/build/bin/thesis.exe`. B1 returned 0 instead of 2; B2 and B4 were
incorrectly rejected; B3, B5 and B6 incorrectly passed check. The B7 native
regression reproduced growth in declaration count on repeated inference.

The first module fixture used an untyped empty List and failed for that
independent reason; it was corrected to a typed nonempty input before the
module fix was evaluated. A proposed closure shadowing control was also
corrected because the language already prohibits parameter shadowing.

| Finding | Verified cause and minimal repair | Regression coverage |
| --- | --- | --- |
| B1: module library calls hijacked by root names | Resolver left standard combinator references unqualified; injection resolved those names in the root scope. Bind them to an internal library identity during module resolution, then rewrite that identity to the injected library symbol. Retain source spelling for formatting and diagnostics. | All five root collisions, next result, and a same-signature custom collect that previously produced a silent wrong answer. |
| B2: constructor callback rejected | Callback compatibility compared the exact constructor Payload with the declared nominal Variant through a closure. Apply existing nominal compatibility recursively through closure signatures and Iterator storage. | Generic and ordinary enum map callbacks execute and return 42; distinct enum identity and nested callback input mismatches remain rejected. |
| B3: undeclared trait obligations accepted | Declaration checking lost symbolic types at binders and intermediate expressions, and omitted defaults. Traverse actual closure, block, for and match scopes; carry declared generic return types without monomorphizing; require the caller's declared bounds. | Paired missing-bound rejection and bounded execution for callbacks, named and immediate closure calls, constrained calls, loops, Option and enum match binders, and enum field projection; default rejection and concrete callback control. |
| B4: Iterator<Self> rejected | The Self container validator omitted Iterator. Add its existing one-argument validation path, preserving substitution and normal ABI checks. | Drain implementation executes with Iterator<Int> and returns 42. |
| B5: impl example output guard omitted | Impl examples inferred call/expected values but omitted the normal Iterator output guard. Invoke that same guard. | Direct Iterator and Option<Iterator> examples are rejected during check. |
| B6: forward enum payload boundary omitted | Early safety checks saw unregistered fields as safe. Record resolved Iterator inputs and recheck them after enum shapes and specializations are registered, using the existing visited-set traversal. | Forward closure-bearing enum and trait-only annotation inputs are rejected before code generation. No runtime UAF claim is made. |
| B7: repeated inferTypes duplicated enum specialization | Each inference started with an empty specialization cache although signatures/impl targets still named generic enums. Restore cache entries using canonical origin identity and stored type arguments, populate enum metadata, recheck constraints, and preserve instance limits. | Three inference passes keep the same declaration count for a concrete enum impl and parameter signature; a restored constrained enum still invokes the new pass's constraint hook. |

B7 is an inherited generic-core defect, not a new phase 3 regression. The
existing generics.h/.cpp and generics_impl.inc monomorphization engine is
retained; no alternative specialization engine or AST/Ty layout was added.

After fixes, original audit inputs using this clone's compiler produced:

- B1 test: exit 0, expected/actual 2; B1 run: exit 0, prints 2.
- B2 test: exit 0; its original expected length 1 passes. The new payload
  extraction tests additionally return 42.
- B3 check: exit 1, dependent method requires trait bound: T: M.
- B4 test: exit 0, returns 42.
- B5 check: exit 1, Iterator output is unsupported.
- B6 check: exit 1, Iterator cannot retain Unit or closure values.
- B7 native three-pass and restored-constraint checks: pass.

## Original verification at 67665a3

Only this clone's cpp/build was deleted before the final build. Windows
cmd.exe ran build.cmd from its cpp directory with TEMP and TMP set to
F:/thesis-phase3-integration-tmp. CMake selected shared LLVM 23.1.5; MSVC
Release completed 47 steps in 24.30 seconds, exit 0. The build log contained
no FAILED, fatal error, compiler error, linker error, or CMake Error markers.
Existing LLVM header warnings remain.

Clean-build CTest: **9/9, exit 0, 76.70 seconds**.

| Target | Result |
| --- | --- |
| phase3 | 59 cases, 0 failures (36 added since the audited commit) |
| iterators | 45 cases, 0 failures |
| generics | 65 cases, 0 failures |
| modules | 69 regressions, 0 failures |
| unit | 97 tests passed |
| formatter | 6069 checks; 25 corpus files parsed and idempotent |
| golden | 28 snapshots matched; fixture inventory complete |
| cli | passed |
| collections_runtime | passed |

All 25 recursively discovered examples files, including examples/lib/math.ths,
exited 0 with **115 passing examples**. Native run examples/phase3.ths
exited 0 and printed 42. All binaries came from this clone's clean build.
Raw captures remain ignored under cpp/build/audit-verification. They are not
commit inputs.

## Self-review and delivery boundary

- PASS correctness: seven findings have executable regression coverage;
  original CLI reproductions were rerun after repair. Positive and negative
  controls preserve nominal identity, closure signatures, and scope rules.
- PASS boundaries: existing Result ABI, Option propagation, resource guards,
  unsupported payload/output checks and mutable collection representation
  remain in force. Constraints are rechecked on restored instances.
- PASS security: no secrets, new network calls, package installation, or
  authentication changes. No security exploit path identified by this work.
- PASS performance/scope: the new declaration traversal follows the existing
  AST; final Iterator checks reuse existing enum metadata and visited sets.
  No speculative refactor or dependency was introduced. Existing large type
  checker structure is retained rather than split for stylistic targets.
- PASS hygiene: git diff --check passes; only source, tests and documentation
  are staged. Logs and build outputs are excluded.

No new independent reviewer was run in this repair session. The independent
NOT READY report remains the source of the findings; self-review and passing
checks are not described as an independent readiness sign-off.

The seven reported fixes are complete within the delivered static traits and
eager iterator scope. This is not a claim of unrestricted phase 3 support.
Dynamic trait objects, associated types, generic traits, blanket/generic impls
and generic methods remain unsupported. Iterators are eager shallow snapshots;
copies share a cursor and only next advances it. Map/Graph iteration and
Unit/closure payloads and Iterator output remain rejected. Mutable collections
retain Int/Bool/Text storage. Map/filter still copy immutable Lists in O(n²)
and snapshot allocation lasts for the process. Named generic functions are
called through typed closures instead of passed as first-class function values.
The B3 follow-up above supersedes the original repair-complete conclusion.
