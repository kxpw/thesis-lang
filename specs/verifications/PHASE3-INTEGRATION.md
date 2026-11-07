# Phase 3 integration verification

Type: native integration verification
Context: independent clone `/mnt/f/thesis-phase3-integration-verified`, branch
`feat/phase3-integration-verified`; common baseline
`49f58761a369bc771d97f9b5a2165f9803c69b4d`.

## Provenance and scope

The clone has its own `.git` directory; git-dir and common-dir both resolve
to `.git`. No worktree was created. Real source branches were fetched from
`/mnt/f/thesis-phase3-traits-verified` and
`/mnt/f/thesis-phase3-iterators-verified`. Only post-baseline feature commits
were cherry-picked: ten traits commits through
`d7f0c2532c40acf3b53b0c3f73834cbbbff4f35f`, followed by the two iterator
commits `09cf566` and `d2da806489bc40b4a25ff4956cf8ca16c1e070b3`.
The shared types/import files auto-merged; behavior was then inspected and
tested. No foreign parent-history merge or whole-file override was used.
The original uncommitted PHASE3 plan is retained with an explicit current
contract override and completion status.

## Red/green evidence

The first integrated clean build succeeded, but CTest was 7/8: the existing
generic test `impl Option and propagation` failed with
`reserved iterator function: next`. A new native integration target then
reproduced two failures: the user generic `next` collision, and iterator
operations used only in implementation methods producing an unknown `fold`.
After correcting valid fixture syntax, the initial integration slice was
12 cases with exactly those two failures.

The fix isolates colliding library helper names and rewrites internal
library calls, and scans impl method bodies/examples when detecting library
use. Added tests cover all five public combinator name collisions. Removed
the unused payload cache and the lossy Result layout memoization; LLVM's
structural type uniquing now uses actual storage field types directly.
`Program.decls` remains `std::deque`; existing generic substitution and
monomorphization APIs remain in use.

## Final native verification

Deleted only this clone's `cpp/build` and ran `build.cmd` through Windows
`cmd.exe`, with TEMP/TMP `F:/thesis-phase3-integration-tmp`. The clean
MSVC Release build exited 0 in 23.7 seconds, completing 47 build steps.
CMake selected LLVM 23.1.5 from the shared preinstalled LLVM directory and
its home directory was this clone's `cpp`. Build output was checked for
`FAILED:`, compiler errors, fatal errors and linker error codes: none.
Warnings from LLVM headers remain; they did not fail the build.

CTest ran from this clone's cpp directory, using only its own binaries:

| Target | Actual result |
| --- | --- |
| phase3 | 23 cases, 0 failures |
| iterators | 45 cases, 0 failures |
| generics | 65 cases, 0 failures |
| modules | 69 regressions, 0 failures |
| unit | 97 tests passed |
| formatter | 6069 checks passed |
| golden | 28 snapshots matched; fixture inventory complete |
| cli | passed |
| collections_runtime | passed |

CTest: 9/9 passed, exit 0, 69.11 seconds.
All 25 `.ths` files under examples were executed with this clone's
`thesis.exe test`: 115 example assertions passed, no failing files.
A separate native `run examples/phase3.ths` exited 0 and printed 42; the CLI
also printed its normal warnings for functions without individual examples.

The integration suite covers constrained generic calls inside typed
map/filter/fold callbacks; concrete generic enum/Option/List storage; mixed
Int/Text aggregate layouts in one emitted module; repeated module aliases
and selective imports; private dependencies and default callbacks; Option
propagation; producer-frame lifetime; signature/Result/closure ABI rejection;
forward trait declarations; cache reuse and repeat inference; the 128-instance
resource budget and recursively growing types.

## Review and hygiene

Two fresh read-only reviewer contexts independently inspected the integration
diff and native tests. Both reported no reproducible blocker. The first
reviewer inspected source through read-only tools; the second reviewed an
explicit attached diff/test snapshot after an earlier CLI capture failed to
return a report. The second review's suggested forward-declaration gap was
closed with an additional passing native test. Review comments are evidence,
not substitutes for the native checks above.

Self-audit: the edits are restricted to integration behavior, regressions,
examples and user/verification documentation. No dependencies, remote
packages, concurrency, LSP, JIT enablement or ABI broadening were added.
Known eager iterator performance/allocation limits and static trait limits
remain documented. No required in-scope integration task is missing.
`git diff --check` passes. Raw build/test/review captures are local ignored
artifacts under `cpp/build/integration-verification`, not commit inputs.
No edits, builds or commits targeted the main repository; no push, main
merge, remote reconfiguration or other clone cleanup was performed.
