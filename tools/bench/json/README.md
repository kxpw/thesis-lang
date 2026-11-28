# JSON library benchmark

Run from the repository root with a built Thesis compiler, Go, Rust/Cargo and Python on PATH:

```sh
python tools/bench/json/run.py
```

Use `--offline` when Cargo dependencies are already cached, `--thesis <path>` for a different compiler, or `--only small --samples 1 --batch-ms 30` for a smoke run. The default output is `tools/bench/json/build/results.json`; `--output` preserves a report elsewhere. Build artifacts and fixtures stay under `build/`.

For an interleaved before/after comparison, add `--baseline-ref <git-revision>`. The runner builds that revision’s JSON source with the same Thesis compiler and driver, then includes it as `Thesis before` in the same shuffled rounds. Use `--baseline-source <path>` instead when the baseline is an uncommitted snapshot. The report records both source hashes and the baseline revision if available. The `dense-escapes` fixture exercises repeated escapes inside one string rather than distributing them across an array.

To isolate the effect of each change, add `--variant LABEL PATH` once per additional Thesis snapshot. The runner verifies each variant against the same fixtures and includes it in the same shuffled rounds with its own recorded source hash.

This uses the implementation in `examples/json.ths` directly (only the demonstration `main` is replaced). It does not use the simplified flat-array scanner in `tools/bench/cases/json_parse`. The comparison uses dynamic JSON values: Thesis `Json`, Rust `serde_json::Value`, Go `encoding/json` into `any`, and Python's standard `json`. Internal parser/renderer helpers have no comparable public API in these libraries and are not separately timed.

- `parse`: valid JSON text to a dynamic value.
- `text`: pre-parsed dynamic value to compact JSON. Parsing the input is outside the timed batch.
- `round`: parse, serialize, parse again, and compare structurally.
- `reject`: reject malformed JSON with a trailing comma after a substantial valid prefix. This measures the error path for that specific input, not all error types.

All languages use identical UTF-8 fixtures; parse and serialization results are compared to the fixture value outside timing. Rust and Go normally sort object keys, Thesis and Python keep insertion order; byte identity is not expected. Types, escaping behavior, diagnostics, memory management and validation strategies also differ, so this compares these library configurations, not language speed in isolation.

For the dense-escape parser ablations, run `python tools/bench/json/profile_escape.py`. The variants use fixture-specific substitutions and are verified against the same parsed value. `known-close` skips the closing-quote scan; `slice-known-prefix` still allocates and copies the byte slice but replaces UTF-8 validation and Text materialization with a known literal; `known-prefix` also skips the slice; `known-chunk` substitutes the known combined prefix and first escape. These are end-to-end counterfactuals, not additive per-stage measurements. In particular this design cannot separate UTF-8 validation from Text allocation/copying or isolate the cost of all allocations.

`fused-scan-experiment.patch` records a rejected experiment: decode and find the closing quote in one pass on valid input, then rescan only on errors that need the original diagnostic precedence. Its tested snapshot is not the library implementation. The benchmark showed only about 1–3% lower parse medians on the three tested fixtures and a higher dense-escape round-trip median.

For direct per-stage measurements, run `python tools/bench/json/stages.py` (requires `clang` and `llvm-ar`). It generates a benchmark-only instrumented copy of the real parser, checks its output against the fixture, and prints elapsed time and calls per parse for each stage after the hot loop. The control times only the whole parse with the same monotonic clock. The adjusted estimate subtracts one measured empty interval per stage call; it does not remove all FFI, allocation-lifetime or code-generation effects. The unattributed remainder includes parser work outside the measured spans and timer overhead. The stages also time literal recognition and individual `list_append` / `map_put` operations. These intervals do not include all container control flow or ownership costs, and instrumentation itself can affect them. The current string path times the direct `Bytes` range conversion as one interval; the separate slice row has zero calls. The number scan row includes mantissa accumulation, while the conversion row times final short-number conversion or the native fallback; exponent scanning is outside those rows. Run `run.py` separately for comparable end-to-end figures against Rust, Go, and Python.

Timing is taken inside each worker after reading the file and warming the operation. Each sample is a fresh process; the interval includes looping and ordinary memory management, but excludes starting the process, compiling, file I/O, and reporting. Batch counts are calibrated per case/language, and the four languages run serially in a seeded shuffled order per round. The default is seven samples targeting 125 ms per batch. Thesis currently uses the millisecond wall clock, while the other workers use monotonic high-resolution timers. Reported per-op values are batch medians divided by the iteration count, not individual-call latency percentiles.
