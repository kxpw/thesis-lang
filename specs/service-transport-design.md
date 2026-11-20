# Service transport and scoped network resources

Status: implementation work package, 2026-11-20.

Language network handles remain opaque pointer-sized ABI values. Their bits identify
a registry entry and are never dereferenced. Entries hold shared operation leases;
closing removes the registry entry, prevents new operations, closes the socket and
lets outstanding operations retain the control block until completion. Identities
are not recycled, so a closed token cannot accidentally name a new connection.
Control-block storage is proportional to live/in-flight handles, rather than
connection history. The hash table may retain reusable capacity from peak load.

New handles default to the current evaluation lifetime frame, so temporary
resources passed to a loop condition are closed after each condition evaluation.
An actual resource-bearing let initializer promotes only its resource result
paths (including when/match branches and a resource-bearing match scrutinee) to
the binding's lexical frame. The condition's unrelated temporary arguments are
not promoted. Exiting the owner frame closes outstanding handles; explicit close
stays idempotent. Borrowed parameters are never registered as owned resources. Returned
ordinary values and foreign handles keep their existing rules. This work does not
introduce user-defined destructors or permit resource escape.

Resource bindings cannot be reassigned (T0475), including FileReader/FileWriter
and Result<Resource, E>. Without an explicit ownership transfer rule, assigning
an inner resource to an outer name would outlive its actual owner. Ordinary
Result<Bytes, E> remains assignable. Existing borrowed aliases do not acquire
cleanup responsibility. Scope cleanup covers normal control flow and Result
errors; recoverable runtime traps using longjmp are a separate unwinding boundary.

Nonblocking transport waits use one monotonic absolute deadline. Closing and task
cancellation wake suspended operations. Linux/macOS readiness uses epoll/kqueue
to park scheduler tasks; a deliberately selected
blocking backend remains a compatibility mode. DNS and computation without a
cancellation checkpoint are separate blocking boundaries, not covered by an I/O
deadline guarantee.

`thesis_task_cancel_token()` lets a synchronous native service borrow its caller's
task cancellation flag, including the thread backend. It returns null outside a
task. An observer may read that atomic flag from another thread, but must stop
and join before the current task entry returns. This supports shutting down a
service which is otherwise joining its own children without introducing implicit
task cancellation inheritance or exposing a language value.

The internal `thesis_net_set_deadline_ms(handle, ms)` starts a total positive
millisecond budget now, or clears it when ms <= 0. `thesis_net_connect_timeout_raw`
starts its positive budget at entry; DNS is synchronous, but an exhausted budget
fails before TCP work after resolution returns. Successful connections inherit
the same absolute deadline. Original connect remains unbounded by default.
The language's existing NetError variants are unchanged: raw transfer timeouts
remain SendFailed/RecvFailed, and HTTP can classify its own expired deadline as
HttpError.Timeout. Explicit blocking compatibility mode cannot interrupt old
unbounded native blocking syscalls; timed connections use nonblocking syscalls
with deadline probes even in that mode.

Validation: real loopback connection churn returns registry size to baseline;
closed tokens remain invalid after further creation; close while receiving keeps
operation storage alive; lexical exit closes unclosed handles including loop and
error paths. Windows IOCP keeps submitted buffers until completion. Cross-platform
claims require platform execution and are reported separately from compile checks.
