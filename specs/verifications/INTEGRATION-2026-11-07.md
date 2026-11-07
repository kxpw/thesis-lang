---
type: verification
context: feat/restore-llvm-emitter final integration
---

# Windows integration verification

Baseline: `889e2f578a226ac3b6f9aab0724e73d2fa42b374`. The four existing uncommitted fixes in CMake, CLI, CLI tests and `examples/stdlib.ths` are preserved in this integration. No reset, checkout, stash replacement or partial feature merge was used.

Selected patches: `26c5d0f` (diagnostic paths) and `c050ecb` (documentation), applied without a commit and corrected against the actual source. The package-security patch was replaced with tested boundary checks. The JIT, Option/?, source formatter and pub/namespace branches were excluded.

## Verification

Environment: Windows x64, MSVC 14.51.36231, LLVM 23.1.5, Release build. Run from `cpp`:

- `build.cmd`: PASS.
- `build\bin\unit_tests.exe`: PASS, 93 tests.
- `build\bin\cli_tests.exe build\bin\thesis.exe`: PASS, including large integers, package check/emit/build, malformed manifests, dependency/entry/import containment, Windows junction escapes, alias rejection, combined-name conflicts, import/package depth limits, directory depth limits and concurrent native runs.
- `build\bin\golden_tests.exe build\bin\thesis.exe`: PASS, 28 diagnostic snapshots and complete fixture inventory. Only the two old import-cycle snapshot separators were changed; no bulk blessing.
- `build\bin\collections_runtime_tests.exe`: PASS.
- `build\bin\thesis.exe test ..\examples`: PASS, 75 examples.
- `git diff --check` and staged equivalent: PASS.

## Review

- PASS correctness: check/test directory targets recognize a package manifest; diagnostics use `/` in human, short and JSON output; flattened package/import declarations reject duplicate names.
- PASS scope and dependency checks: no new dependencies or ABI changes; no Option, formatter or visibility fragments were introduced.
- PASS security checks for this release path: manifest keys and sections are validated; canonical paths stay within documented roots; recursion and module/package counts are bounded; directory scans reject Windows reparse points; temporary build directories use random names, atomic exclusive creation and in-process ownership checks before cleanup.
- PASS JIT release gate: `run` uses the native subprocess path, and `--jit-host` returns a failure instead of opening an IPC endpoint. Old JIT source remains dormant.

## Exclusions and residual risks

- ORC JIT remains disabled. IPC peer authentication, current-user endpoint ACLs, runtime symbol registration, separate stdout/stderr capture and `/MT` flush behavior still need a complete tested implementation. An already-running host from an older binary is not stopped by this change.
- Option/?, source formatter, pub/namespace and alias semantics are not shipped. Alias syntax is rejected at load time. Existing Result ABI is unchanged.
- Workspace containment is the top-level package's parent directory, deliberately allowing sibling local packages. It is not a sandbox for hostile users with write access to that workspace. Canonicalization and later file access are not atomic against concurrent filesystem replacement.
- Windows build directories inherit the current user's TEMP ACL. Shared writable TEMP roots and same-account hostile processes are outside the current guarantee; Unix permissions are restricted after exclusive creation, and Unix behavior was not tested here.
- Programs launched by run/test execute native code without a sandbox or execution deadline. Per-module source/AST size limits and aggregate directory-entry budgets remain future hardening work.
