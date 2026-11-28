"""Case table for the stdlib benchmark: workloads, sizes, operations, checksums.

This file is the single source of truth for a module's workload *and* its expected
output. It defines the data builders (imported by `<module>.py`, the reference
implementation) and computes every checksum from the same definitions the four
programs implement — a language that disagrees is wrong, not merely slow.

Each case is `name -> Case(operations, checksum, ops_kind)`. `operations` is the
number of logical operations the interval covers, so a language's total ns divided
by it is the per-operation cost the report prints; `ops_kind` names one operation.
"""

from dataclasses import dataclass

N = 16384  # large collection size
R = 16  # passes over the large collection
M = 16  # small collection size (cases that are O(n) per call)
LOOKUPS = 32768  # lookups over the small collection


@dataclass(frozen=True)
class Case:
    operations: int
    checksum: int
    ops_kind: str


# ---------- shared data definitions (the .py reference imports these) ----------

def sequential(n=N):
    return list(range(n))


def unsorted(n=N):
    """N Ints in [0, n) whose ascending order is not their index order."""
    state = 12345
    out = []
    for _ in range(n):
        state = (state * 1103515245 + 12345) % 2147483648
        out.append(state % n)
    return out


def key_of(x):
    return x % 97


def sum_ints(xs):
    return sum(xs)


def order_sum(xs):
    """Sum (i % 7) * element, so any reordering changes the checksum."""
    return sum((i % 7) * x for i, x in enumerate(xs))


SEQ = sequential()
_TOTAL = sum_ints(SEQ)
_SLICED = SEQ[N // 4: (3 * N) // 4]
_SORTED = sorted(unsorted())
_BY_KEY = sorted(unsorted(), key=key_of)

CASES = {
    'list_append': Case(N * R, _TOTAL * R, 'append'),
    'list_get': Case(N * R, _TOTAL * R, 'read'),
    'list_set': Case(N * R, _TOTAL + N, 'write'),
    'list_slice': Case(R, sum_ints(_SLICED) * R, 'call'),
    'list_concat': Case(R, 2 * _TOTAL * R, 'call'),
    'list_reverse': Case(R, order_sum(SEQ[::-1]) * R, 'call'),
    'list_sort': Case(R, order_sum(_SORTED) * R, 'call'),
    'list_sort_by': Case(R, order_sum(_BY_KEY) * R, 'call'),
    'list_has_hit': Case(LOOKUPS, LOOKUPS, 'lookup'),
    'list_has_miss': Case(LOOKUPS, 0, 'lookup'),
}
