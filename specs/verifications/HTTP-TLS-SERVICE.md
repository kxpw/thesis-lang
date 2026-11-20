# Compiled TLS HTTP service

The service now accepts explicit PEM `Bytes` via `http_serve_tls` and
`http_serve_tls_with_fs`. It creates an immutable shared TLS configuration and
one scoped TLS session per accepted connection. The stream adapter performs no
independent socket polling: encrypted input/output use the existing transport's
deadline and cancellation operations. Plaintext is only returned after TLS
authentication, and bare EOF is not authenticated close_notify.

The compiler thunk remains responsible for actual handler DTO layout. The
runtime's C ABI only receives managed field pointers and output slots. JIT
descriptor domains and closure lifetimes cover all service tasks. Fs reaches
the optional business handler as an explicit argument; credentials are supplied
as Bytes, and loading files belongs to the caller's explicit Fs capability.

Normal teardown queues close_notify and drains encrypted output within a
one-second close bound before destroying the connection. Forced cancellation,
a closed peer or backpressure can prevent delivery; missing authenticated EOF
remains a peer-visible truncation failure. Plain HTTP does not allocate the TLS
encrypted buffer or session.

Fake requests use `ServerOptions.request_limits` rather than the larger parser
defaults. Both service drivers apply the same bounded response validator and
500 serialization path, including malformed headers. Fake Expect100-continue
also sends the interim response before consuming the body.
Protocol tests accept the exact 256 KiB response bound and reject its first
excess byte, and check aggregate header boundaries including delimiters. The
TLS error documentation probes and all six HTTP service examples passed,
including their leak checks.

Executed Python/OpenSSL process tests with default certificate verification,
ALPN http/1.1 and `suppress_ragged_eofs=False`: compiled TLS and TLS+Fs handlers
both returned the expected body and duplicate headers, served the one-request
bound, and completed with authenticated close_notify. The Fs handler really
read a temporary file. Existing plain/imported handler process controls and all
six Windows idle-cancellation backend controls also passed.

This delivery remains the bounded complete-body HTTP/1.1 interface. It does not
claim a language-level streaming request body API, HTTP/2, or arbitrary hard
interruption of user computation/FFI. The native engine and transport are
streaming state machines, and the business interface can be extended separately.
