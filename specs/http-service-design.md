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
```

`max_requests = 0` means run until cancelled; a positive number stops accepting
new work once that many requests have been handled and joins all service tasks.
Fake networking requires a positive bound and runs the same request parser and
compiled handler without opening sockets. Headers preserve duplicates and wire
spelling; bodies remain bytes. Invalid responses become a 500 response and close
their connection. The closure is shared before concurrent use and retained until
all service tasks finish. Every callback establishes the current JIT type domain.

The Fs variant borrows the explicit capability for the entire synchronous serve
call and passes it to the callback as a parameter. The callback checks I/O
against its own parameters, not the outer function's authority. Non-null fake Fs
uses a single connection task to serialize mutable fake state. Capability capture
and resource escape remain forbidden. Function signatures such as `Fn<Fs>` store
no Fs value and may appear inside value collections. Request-body streaming still
requires a separately checked scoped resource contract.

Client keep-alive is only permitted for messages with an unambiguous, completely
consumed boundary. Duplicate conflicting Content-Length, TE/CL ambiguity,
invalid chunk delimiters and bytes after a completed response are errors.
Connections are bounded, exclusively leased and discarded on incomplete/error
responses. TLS ownership remains with the existing TLS provider.

Verification covers fragmented binary requests, repeated headers, fake and real
callbacks, closure captures, teardown, response framing, client ambiguity, and
multiple requests reusing a single connection. Existing text client APIs remain
source compatible.
