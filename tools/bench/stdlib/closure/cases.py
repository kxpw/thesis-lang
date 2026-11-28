"""Case table for the stdlib benchmark: closure and higher-order call overhead.

This file is the single source of truth for a module's workload *and* its expected
output. It defines the closure builders (imported by `<module>.py`, the reference
implementation) and computes every checksum from the same definitions the four
programs implement — a language that disagrees is wrong, not merely slow.

Each case is `name -> Case(operations, checksum, ops_kind)`. `operations` is the
number of logical operations the interval covers, so a language's total ns divided
by it is the per-operation cost the report prints; `ops_kind` names one operation.
"""

from dataclasses import dataclass

CALLS = 1_000_000  # closure invocations per pass
R = 8  # passes over the calls
CAPTURE_K = 5  # the local Int the capturing closure holds
DYN_CONSTANTS = (3, 5, 7, 11)  # one captured multiplier per closure in the table


@dataclass(frozen=True)
class Case:
    operations: int
    checksum: int
    ops_kind: str


# ---------- shared definitions (the .py reference imports these) ----------

def make_direct():
    """The non-capturing closure under test: `|x: Int| → x * 3 + 7`."""
    return lambda x: x * 3 + 7


def make_captured(k):
    """The capturing closure under test: `|x: Int| → x + k`."""
    return lambda x: x + k


def apply_twice(f, x):
    """The higher-order function: call the closure twice, `f(f(x))`."""
    return f(f(x))


def make_scaled(k):
    """A closure that captures one multiplier: `|x: Int| → x * k`."""
    return lambda x: x * k


def make_dyn_table():
    """The runtime closure table: four closures, each capturing its own constant."""
    return [make_scaled(k) for k in DYN_CONSTANTS]


def call_from_table(table, i):
    """Pick a closure out of the table at runtime and call it."""
    return table[i % len(table)](i)


def _checksums():
    """Compute every case's expected checksum with the same closures the cases use."""
    direct = make_direct()
    captured = make_captured(CAPTURE_K)
    higher = make_direct()
    table = make_dyn_table()
    direct_total = 0
    capture_total = 0
    higher_total = 0
    dyn_total = 0
    for i in range(CALLS):
        direct_total += direct(i)
        capture_total += captured(i)
        higher_total += apply_twice(higher, i)
        dyn_total += call_from_table(table, i)
    return (direct_total * R, capture_total * R, higher_total * R, dyn_total * R)


_DIRECT_CHECKSUM, _CAPTURE_CHECKSUM, _HIGHER_CHECKSUM, _DYN_CHECKSUM = _checksums()

CASES = {
    'closure_call': Case(CALLS * R, _DIRECT_CHECKSUM, 'call'),
    'closure_capture': Case(CALLS * R, _CAPTURE_CHECKSUM, 'call'),
    'closure_higher_order': Case(CALLS * R, _HIGHER_CHECKSUM, 'call'),
    'closure_dyn': Case(CALLS * R, _DYN_CHECKSUM, 'call'),
}
