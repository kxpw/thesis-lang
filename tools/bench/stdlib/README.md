# Stdlib per-function benchmarks

Four implementations of the same pure-data builtin workload: Thesis, Rust, Go,
Python. The target for every case is `Thesis / peer median <= 1.00x`, where the
peer median is the median of the Rust, Go, and Python per-operation times.

Each module is a directory with five files:

```text
<module>/
  cases.py      workload definitions, operation counts, expected checksums
  <module>.py   Python reference implementation (also defines checksums)
  <module>.rs   Rust
  <module>.go   Go
  <module>.ths  Thesis
```

`cases.py` is the single source of truth. It both builds the fixtures and
computes each `Case(operations, checksum, ops_kind)` from the same definitions
the four programs implement. A language whose checksum disagrees is wrong, not
slow; the runner aborts before timing it.

Run one module:

```sh
python tools/bench/stdlib/run.py text --samples 11 --warmup 2
```

Run every module and write one merged JSON table:

```sh
python tools/bench/stdlib/run_all.py --samples 11 --warmup 2 \
    --output specs/perf/stdlib-<date>.json \
    --markdown specs/perf/stdlib-<date>.md
```

For a report, run the suite several times and merge the per-case samples. A
single process can drift with machine load; merging keeps every sample and
takes the median over the union (the checksums must agree across runs):

```sh
python tools/bench/stdlib/run_all.py --samples 11 --warmup 2 --output specs/perf/stdlib-<date>-run1.json
python tools/bench/stdlib/run_all.py --samples 11 --warmup 2 --output specs/perf/stdlib-<date>-run2.json
python tools/bench/stdlib/run_all.py --samples 11 --warmup 2 --output specs/perf/stdlib-<date>-run3.json
python tools/bench/stdlib/merge_runs.py specs/perf/stdlib-<date>-run1.json \
    specs/perf/stdlib-<date>-run2.json specs/perf/stdlib-<date>-run3.json \
    --output specs/perf/stdlib-<date>.json
```

The runner builds the Thesis AOT binary with `thesis build`, Rust with
`rustc -O` (or `cargo build --release --offline` when `RUST_CRATES` lists
dependencies), Go with `go build`, and each run uses an in-process
high-resolution monotonic clock, not process wall time. Samples alternate
language order with a fixed seed so machine drift hits every implementation.

## Paired A/B mode

To compare two Thesis compiler builds on the same machine, use `ab.py` instead
of two `run_all.py` passes. It builds both AOT binaries and measures them in
interleaved rounds (`A,B` then `B,A`, ...) so load drift hits both sides, then
reports min / p25 / median and the share of rounds where B was faster:

```sh
python tools/bench/stdlib/ab.py records \
    --a path/to/old/thesis.exe --b path/to/new/thesis.exe \
    --samples 21 --output specs/perf/records-ab.json
```

Both binaries must produce the module's checksums, and `--a` == `--b` is a true
null control (AOT builds are reproducible): its ratios stay near 1.00. For
1–10 ns cases judge min or p25, not a single-run median — identical binaries
can differ by ~15% in median under machine load.

## Module contract

Thesis programs are compiled with a generated preamble that declares
`bench_tick`, `bench_finish`, `bench_reset`, `bench_read`, and a `bench_print`
helper. A module must:

- define `fn main(ffi: Foreign, out: Console) -> Unit`;
- call `bench_reset(ffi)` once;
- call `bench_tick(ffi)` before an interval and `bench_finish(ffi, start, slot)`
  after it, one slot per case;
- emit exactly one line per case through `bench_print(ffi, out, name, slot, checksum)`.

Python prints the same `<case> <ns> <checksum>` rows. Rust and Go use their own
clocks (`Instant`, shared `tick`/`finish`/`report`). Time only the operation
named by the case: fixture construction and checksum scans stay outside the
timed interval unless the case is itself the constructor.

## Coverage

Measured: List, Set, Text, Bytes, Decimal, BigInt, FloatArray, regex, and the
Float/Int conversions. Four language-feature modules cover the control-flow and
representation costs those builtins do not: `closure` (closure calls, captures,
higher-order functions, runtime-selected closure values), `option_result`
(`Option`/`Result` construction, `match` dispatch, error propagation),
`records` (field and nested-record reads, recursive trees with boxing and
reference counting) and `equality` (structural `==` on lists, results and
field-carrying enums). `concurrency` covers `spawn`/`join` task creation and a
sharded parallel sum; it is reported with the scheduling-model caveats its
README documents. Map operations and JSON parsing have separate harnesses
(`tools/bench/map_ops/`, `tools/bench/json/`) because their APIs expose
pre-sized constructors and parser-specific stages. I/O, network, filesystem,
process, compression, crypto, and HTTP cases are not in this suite: their cost
is dominated by the OS or an external provider, not by a language builtin.

The feature modules time idiomatic code, so a peer compiler may eliminate work
the Thesis program still performs: Rust and Go inline a statically known closure
into arithmetic, Rust's `Option<i64>` needs no tag, and a compiler may scalarize
a record. `closure_dyn` and the recursive-tree cases keep a runtime-selected
value or a heap node in the interval for all four languages, so use those when
the question is "what does the representation cost at run time".
