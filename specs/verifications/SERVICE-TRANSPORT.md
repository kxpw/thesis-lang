# Scoped network resources and cancellable transport

Implementation: `d1a90de` plus the following native caller cancellation-token
slice. Design: [service-transport-design.md](../service-transport-design.md).

Environment: Windows x64, MSVC 19.51, LLVM 23.1.5, Release; Linux runtime
checks executed through WSL Debian-13 with g++.

## Implemented

- Opaque pointer-sized network tokens are never dereferenced or recycled.
  Registry removal blocks new operations; outstanding shared leases retain the
  control block until the submitted operation returns. Live control-block
  storage returns to baseline after connection churn and close races.
- The compiler closes temporary network resources at evaluation exit and
  promotes resource-producing let result paths to the binding's lexical frame.
  Covered paths include loop conditions, when/match results, successful match
  bindings, break/continue, Result error returns and borrowed parameters.
- Resource reassignment reports T0475, including FileReader/FileWriter and
  Result<Resource, E>; ordinary Result<Bytes, E> remains assignable.
- IOCP and WSAPoll waits use cancellable scheduler nodes. Cancelled IOCP
  requests retain their buffers and OVERLAPPED until the real completion is
  collected. POSIX uses epoll/kqueue and a wake pipe, with an ordered deadline
  table rather than scanning every connection on each event.
- Internal timed connect and shared send/recv deadlines preserve existing
  untimed ABI entry points. Native synchronous adapters can borrow a current
  task cancellation flag; their observers must finish before the task returns.

## Executed checks

| Check | Result |
|---|---|
| `build.cmd thesis net_resource_tests net_resource_diagnostic_tests -j 2` | Passed after the concurrent vcvars log fix |
| `ctest --test-dir build -R '^net_resource' --output-on-failure` | **6/6 passed**, 2.05 seconds |
| Native IOCP / WSAPoll / thread fallback | All passed, including cancellation-token observation from another thread |
| Resource scope examples with `--leak-check` | **12 passed, 0 imbalances** |
| Four resource reassignment diagnostics | All reject with T0475; Bytes Result assignment remains accepted |
| Linux standalone runtime, one M:N worker | Passed: loopback churn, close race, parked receive with another runnable task, cancellation |
| Linux ASan + UBSan, thread fallback | Passed, zero reported failures; used thread fallback because ucontext switches are not annotated for ASan |
| `git diff --check` / fixture `format --check` | Passed |

The Linux runtime binary links `tests/net_resources.cpp`,
`tests/runtime_type_resolver.cpp` and the core runtime source set directly,
without requiring the LLVM frontend. The sanitizer command uses
`-std=c++17 -O1 -g -pthread -fsanitize=address,undefined` and
`ASAN_OPTIONS=detect_leaks=1 THESIS_SCHED=thread THESIS_WORKERS=1`.

## Boundaries

- macOS kqueue code is provided but was not executed on macOS in this package.
- POSIX high-concurrency throughput/p99 and large connection-scale memory
  budgets were not measured here. A shared listener may wake several readiness
  waiters; the HTTP service's accept topology needs its own load verification.
- DNS is synchronous. An expired timed-connect budget is checked immediately
  after resolution, but cannot interrupt the resolver itself.
- Pure computation, uninstrumented blocking FFI and other capabilities without
  the wait protocol are not forcibly cancelled. IOCP cancellation still waits
  for kernel completion.
- Normal scopes and Result error exits are covered; recoverable traps using
  longjmp remain a separate unwinding boundary. ForeignHandle cleanup is
  unchanged, and automatic cleanup in this slice is for network resources.
- Full repository integration tests belong to the parent integration branch;
  this worktree ran the relevant runtime/compiler regressions, not a new claim
  that every existing CTest target was rebuilt here.
