# Structured HTTP service cancellation

The native service observes the owning task's borrowed cancellation token. The
observer is stopped and joined before the synchronous service call returns.
Service task handles are first joined, then the observer is joined, and only
then are task handles destroyed; destruction requests cancellation and cannot
replace an ordinary join.

Accepted connections are registered by every backend, including native thread
slots. Registration, removal and cancellation use the same mutex, so the owner
cannot destroy a control block while the observer closes it. No network wait is
performed while holding this registry mutex. Connection close only stops I/O;
the owning worker destroys the object after its operation has returned.

Nonblocking send/recv check the closed state under a short socket mutex. Native
poll fallback runs outside that mutex and checks cancellation in at most 25 ms.
This prevents a reused descriptor from receiving an operation intended for an
already closed connection. IOCP/Poll waits drain their cancellation completion.

Normal request-count shutdown only closes the listener and preserves reserved
responses. Caller cancellation and spawn/observer startup failure close active
I/O before joining. Arbitrary pure computation or blocking FFI still must return
cooperatively; this is not a hard interruption mechanism for arbitrary code.

Executed `tests/http_service_cancel.py`: M:N and thread backends, each with
IOCP, Poll and Block on Windows, passed. In every case a real client connected
and remained idle without sending request bytes. A 1500 ms join deadline ended
the service process within the 4-second bound instead of waiting for the
15-second idle timeout. Existing bounded-response process tests also passed.
