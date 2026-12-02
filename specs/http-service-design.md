# HTTP service bridge

The runtime owns protocol framing and sockets. A compiler-generated C ABI thunk
converts managed request fields to `HttpRequest`, calls an immutable thesis
closure, and transfers the resulting `HttpReply` fields to the runtime. No C++
code interprets a thesis enum layout.

```text
HttpRequest.HttpRequest(method: Text, target: Text, headers: List<Text>, body: Bytes)
HttpReply.HttpReply(status: Int, headers: List<Text>, body: Bytes)
http_serve(net: Net, host: Text, port: Int, max_requests: Int,
           handler: Fn<HttpRequest> -> HttpReply) -> Result<Int, NetError>
http_serve_with_fs(net: Net, fs: Fs, host: Text, port: Int, max_requests: Int,
                   handler: Fn<Fs, HttpRequest> -> HttpReply) -> Result<Int, NetError>
http_serve_tls(net: Net, certificate: Bytes, key: Bytes, host: Text, port: Int,
               max_requests: Int, handler: Fn<HttpRequest> -> HttpReply)
               -> Result<Int, TlsServeError>
http_serve_tls_with_fs(net: Net, fs: Fs, certificate: Bytes, key: Bytes,
                       host: Text, port: Int, max_requests: Int,
                       handler: Fn<Fs, HttpRequest> -> HttpReply)
                       -> Result<Int, TlsServeError>
TlsServeError = ListenFailed | Configuration | AcceptFailed | Cancelled
```

`max_requests = 0` means run until cancelled; a positive number stops accepting
new work once that many requests have been handled and joins all service tasks.
Fake networking requires a positive bound and runs the same request parser and
compiled handler without opening sockets. Headers preserve duplicates and wire
spelling; bodies remain bytes. Invalid responses become a 500 response and close
their connection. The closure is shared before concurrent use and retained until
all service tasks finish. Every callback establishes the current JIT type domain.
The real and fake drivers share a 256 KiB request/response body limit and a
32 KiB header limit. Fake Expect100-continue emits the interim response before
consuming the body. Invalid fake request input terminates the bounded fake
service; the real service can continue accepting other connections.

TLS credentials are explicit PEM Bytes, each at most 1 MiB. Invalid credentials
return Configuration before listening. Loading credentials from files belongs
to the caller's Fs capability. Each connection owns a scoped TLS session whose
encrypted I/O shares the existing transport deadlines and cancellation. Normal
teardown attempts authenticated close_notify with a one-second drain bound;
forced cancellation, peer closure or backpressure can prevent alert delivery.
Plain HTTP allocates no TLS buffer or session.

The Fs variant borrows the explicit capability for the entire synchronous serve
call and passes it to the callback as a parameter. The callback checks I/O
against its own parameters, not the outer function's authority. Non-null fake Fs
uses a single connection task to serialize mutable fake state. Capability capture
and resource escape remain forbidden. Function signatures such as `Fn<Fs>` store
no Fs value and may appear inside value collections. Request-body streaming still
requires a separately checked scoped resource contract.

Handlers exported from another module keep their nominal request/reply types.
The service validates the actual handler's nongeneric single-variant records
(variant names, field names, and field types) and emits those exact layouts.
It does not coerce an imported DTO to a caller-local enum identity, and malformed
records are diagnosed before LLVM emission.

Client keep-alive is only permitted for messages with an unambiguous, completely
consumed boundary. Duplicate conflicting Content-Length, TE/CL ambiguity,
invalid chunk delimiters and bytes after a completed response are errors.
Connections are bounded, exclusively leased and discarded on incomplete/error
responses. TLS ownership remains with the existing TLS provider.

Verification covers fragmented binary requests, repeated headers, fake and real
callbacks, closure captures, teardown, response framing, client ambiguity, and
multiple requests reusing a single connection. Existing text client APIs remain
source compatible.

## Per-request trap isolation (ROADMAP 6.3)

A trap raised by a handler — integer division by zero, an out-of-range index, a
stack budget overrun — used to terminate the whole process. A long-lived service
cannot afford that: one malformed request would take down every connection.

`invoke()` now runs the handler inside `thesis_trap_protect`. A trap that carries
a source location (`file != nullptr && line > 0`) is recorded and control returns
to the recovery point; the request answers `500` with `Content-Type: text/plain`
and the service keeps serving. The trap text and the number of leaked objects go
to stderr; the client sees only the generic body.

Only source-located traps are recovered. A trap with no location is a runtime
defect (allocation failure, internal invariant) and may hold a lock or a
half-written structure, so it still terminates the process with exit code 70.

Recovery discards frames rather than unwinding them; §"Why Windows
discards frames instead of unwinding" below says why and what would change it.

The consequence is a leak, not a crash: the abandoned frames never release the
reference-counted values they held. Each recovery reports the delta, and the
counters stay observable through `thesis_live_objects` / `thesis_live_bytes`.
A service that traps repeatedly therefore grows; the reported delta makes that
visible instead of silent. Recovery points nest (a handler may serve another
service), and the call-chain table is restored to its entry depth so the next
request starts with a clean chain.

### Recovery crosses JIT frames

`longjmp` must cross JIT-compiled frames to reach the recovery point. On POSIX it
does: the saved context is restored without consulting any table. On Win64 it
needs a function-table entry, and JIT'd code had none — `RtlLookupFunctionEntry`
returned null, and MSVC's `longjmp` died with `STATUS_UNWIND_CONSOLIDATE`
(0xC00000FF).

`thesis` now registers the JIT's `.pdata` with `RtlAddFunctionTable`, so both
platforms use the same `setjmp`/`longjmp` recovery. The abandoned frames are still
not unwound (that is the leak documented above), but the stack walk itself is now
well-formed, which also matters for SEH and C++ exceptions raised through JIT code.

Three constraints, each found by breaking something (see `cpp/src/thesis/jit_unwind.cpp`):

* The layer is replaced, not patched, and the replacement must restate the default's
  `setAutoClaimResponsibilityForObjectSymbols` and
  `setOverrideObjectFlagsWithResponsibilityFlags`. Without them `.rdata` constants
  (`__ymm@…`) are unclaimed and materialization fails with `Failed to materialize
  symbols`.
* `setProcessAllSections(true)` is required: `.pdata` has no symbol pointing at it,
  so RTDyld does not allocate it and `registerEHFrames` is never called.
  `SectionRef::getContents()` in `notifyLoaded` returns size 0 for the same reason.
* The table base cannot be a section address. `.pdata` entries are RVA-relative to
  an image base, while JIT code and data live in separately allocated blocks; the
  base is the code block start minus the first entry's RVA.

JITLink was tried first and rejected: this LLVM's COFF backend reports
`out of range of Pointer32 fixup` on `.pdata`, i.e. it cannot yet relocate the
self-relative RVAs there.
