# HTTP service bridge verification

Implemented in the isolated `feat/service-http` worktree with C++17, MSVC
19.51 and LLVM 23.1.5. This is a source and runtime change, not a design-only
delivery.

## Implemented

- `http_serve(Net, Text, Int, Int, Fn<HttpRequest> -> HttpReply)` calls compiled
  thesis closures from the existing HTTP/1.1 server. Request/reply bodies are
  `Bytes`, and repeated headers remain ordered list entries.
- Closure environments are shared before service tasks run, and JIT descriptor
  domains are installed for both Fiber and thread backends. The call joins all
  tasks before the closure or compiled module can be released.
- A positive global request limit reserves handler calls atomically, closes
  the listener to wake pending accepts, preserves already reserved responses,
  and drains service tasks. Zero means an unlimited real service.
- Fake networking invokes the same parser and compiled callback. Invalid
  callback replies become 500 responses in both paths.
- The client exclusively leases keep-alive connections. Bounds: 64 total, 8
  per origin, 32 idle, 30-second idle expiry. Exhaustion reports Connect, not
  a TLS certificate error. Stale GET leases retry once before response bytes
  arrive; POST is never automatically replayed.
- Client framing rejects TE/CL ambiguity, unsupported transfer coding, malformed
  chunk CRLF, extra bytes after a complete message and framing trailers.
- New service records are shape-checked before emission. The integration also
  fixes omitted Bytes handling in enum finite-value analysis and emitter type
  resolution.

## Executed checks

`build.cmd -j2 thesis http_tests http_service_type_tests
http_server_integration_tests` succeeded. The targeted CTest run passed **9/9**:
`http_runtime`, `http_client`, `http_server_protocol`, `http_service`,
`http_service_types`, `http_service_process`, `http_server_io`,
`http_server_poll`, `http_server_block` (7.89 seconds).

The language example passed three assertions with **zero leak imbalances**.
The process test ran a real compiled handler, checked binary response bytes,
duplicate headers, captured Text lifetime, count-based teardown, and rejected
the out-of-range status `4294967496` rather than narrowing it to 200.
The pooled client test demonstrated three HTTP requests over one TCP connection
and empty pool capacity after teardown. Scripted stale connections exercise GET
reconnection; the POST control cannot retry after its listener has closed.

## Remaining scope

The follow-up Fs slice adds `http_serve_with_fs` and passed a real compiled service
that reads a temporary file through its explicit Fs parameter. The language
example now has four passing assertions with zero leak imbalances. Closure effect
controls cover explicit authorization, forbidden capture/return/container
values, List<Fn<Fs>> invocation, imported error identity and generic obligations.

Request bodies and responses remain bounded buffered values; scoped streaming
and native TLS service transport are separate follow-up implementation slices.
Client TCP/TLS connection deadlines will use the transport/provider interfaces
being implemented in parallel. No claim of a throughput improvement is made
without running the workload comparison.
