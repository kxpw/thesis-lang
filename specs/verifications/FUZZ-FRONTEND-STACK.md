# Fuzz frontend stack regression

Environment: Windows x64, MSVC 14.51, LLVM/LLDB 23.1.5, Release, 2026-11-20.

## Captured failure

The integration CTest reported fuzz as a segfault after approximately 5.5 seconds.
Opt-in diagnostic instrumentation isolated the original filesystem-order corpus
run at seed 1, iteration 897: frontend parsing/checking and example collection
completed, and backend validation crashed. Its 72,648-byte input was tabular.ths
with the single mutation `sample_csv()` -> `saple_csv()` at the long nested call.
The original bytes are retained locally in ignored `.scratch/fuzz-crash-897.ths`.

Single-input replay reproduces the failure, so preceding random inputs are not
required. LLDB records exception **0xC00000FD (STATUS_STACK_OVERFLOW)**. The object
disassembly identifies the matching MSVC `types_detail::inferCall` prologue:
`leaq -0x1dfc8(%rsp), %rbp`, followed by a `0x1e0c8` (123,080-byte)
stack allocation. A reduced finite
identity-call chain diagnoses correctly through depth five but overflows the
default host stack at depth six. The committed LF fixture is 210 bytes and has
six identity calls around one undefined call; it is not an infinite compiler
recursion case. The earlier minimization script's 206 count was Unicode
characters, and Windows CRLF produced a 217-byte development file.

Both executables' PE headers reserve a default 1 MiB main stack, but the normal
CLI executes its frontend on a separate **16 MiB** thread via `cliExitCode`.
Fuzz previously called backend validation directly on the unrelated default main
stack. Therefore a valid, bounded compiler test exercised a different resource
contract from its normal consumers.

## Fix and regression contract

The fuzz test host now runs its workload on an explicit 16 MiB Windows/pthread
stack. This is test infrastructure only; no production inference algorithm,
language recursion limit, LSP dependency, or unrelated target was changed.
The reduced undefined-call fixture must produce `UnknownFunction` (T0409), and
a separately generated excessively nested expression must still produce the
existing `StatementNotValue` parser depth diagnostic. The language nesting limit
was not removed or increased.

Corpus paths are sorted before selection. The startup record includes seed,
iteration count, corpus count, an FNV-1a fingerprint of paths/content, and stack
budget. Thus seed mapping is stable for identical corpus contents, and changed
corpora are recognizable. `--input <file>` replays one exact input. Optional
`--checkpoint <prefix>` flushes `<prefix>.ths` and metadata before frontend,
example collection, backend, and formatter stages; default runs have no per-input
trace or checkpoint I/O. Caught failures keep input and reproduction metadata in
`build/fuzz-fail.ths` / `.meta`.

## Measured verification

- Reduced nested-call and parser-depth regression checks pass with their exact
  expected diagnostic kinds.
- Original 72 KiB seed-1/897 input passes isolated replay with its coded error.
- Default **2,000 inputs, mode both, seed 1** pass without crash/uncoded diagnostic.
  On this integration corpus: 314 files, fingerprint 9434742528787824704.
- An incremental build also relinked the requested CLI, incremental and stdlib2
  test targets; their separate results belong to the integration owner.

This fixes host-budget parity, not the large MSVC frame itself. Reducing
`inferCall` stack pressure by splitting builtin/signature inference into smaller
helpers remains a production optimization route. No claim that arbitrary
unbounded nesting is safe, or that all potential inference recursion has been
proven safe, is made by this regression.
