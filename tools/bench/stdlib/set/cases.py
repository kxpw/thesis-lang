"""Case table for the stdlib Set<Int> benchmark: workloads, operations, checksums.

This file is the single source of truth for the module's workload *and* its
expected output. It defines the data builders (imported by `set.py`, the
reference implementation) and computes every checksum from the same definitions
the four programs implement — a language that disagrees is wrong, not slow.

Each case is `name -> Case(operations, checksum, ops_kind)`. `operations` is the
number of logical operations the interval covers, so a language's total ns divided
by it is the per-operation cost the report prints; `ops_kind` names one operation.
"""

from dataclasses import dataclass

N = 16384  # large collection size
R = 16  # passes over the large collection

ADD_TOTAL = R * N * (N - 1) // 2  # sum of every element over all passes


@dataclass(frozen=True)
class Case:
    operations: int
    checksum: int
    ops_kind: str


# ---------- shared data definitions (the .py reference imports these) ----------

def sequential(n=N):
    return list(range(n))


def full_set(n=N):
    """A set holding exactly [0, n)."""
    return set(range(n))


CASES = {
    'set_new_empty': Case(N * R, 0, 'construct'),
    'set_new_single': Case(N * R, N * R, 'construct'),
    'set_add': Case(N * R, ADD_TOTAL, 'add'),
    'set_add_dup': Case(2 * N * R, R * N, 'add'),
    'set_has_hit': Case(N * R, N * R, 'lookup'),
    'set_has_miss': Case(N * R, 0, 'lookup'),
    'set_remove_hit': Case(N * R, 0, 'remove'),
    'set_remove_miss': Case(N * R, N, 'remove'),
    'set_iter': Case(N * R, ADD_TOTAL, 'iterate'),
    'set_equal': Case(R, R, 'equal'),
}
