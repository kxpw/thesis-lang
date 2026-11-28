"""Case table for the concurrency benchmark: workloads, operations, checksums.

This file is the single source of truth for the module's workload *and* its
expected output. It defines the data builders (imported by `concurrency.py`, the
reference implementation) and computes every checksum from the same definitions
the four programs implement — a language that disagrees is wrong, not merely slow.

Two cases, both timed around "create the tasks, join them, add the results":

  spawn_join     R_SPAWN rounds of TASKS trivial tasks (x + 1) each; measures the
                 fixed cost of task creation and joining.
  parallel_sum   R_SUM rounds over WORK Ints split into TASKS contiguous segments,
                 one task adds its segment; measures the per-element cost of a
                 sharded parallel sum.

The checksum of every case is a deterministic i64, independent of thread
interleaving: each task computes its own partial value and the parent adds the
partials in a fixed segment order.
"""

from dataclasses import dataclass

TASKS = 8  # tasks per round
R_SPAWN = 32  # rounds of the spawn/join case
R_SUM = 8  # rounds of the parallel-sum case
WORK = 1_000_000  # Ints summed by parallel_sum
SEG = WORK // TASKS  # segment length
assert SEG * TASKS == WORK, 'the case is only defined for a whole number of equal segments'


@dataclass(frozen=True)
class Case:
    operations: int
    checksum: int
    ops_kind: str


# ---------- shared data definitions (the .py reference imports these) ----------

def bump(x):
    """The whole computation of one spawn_join task."""
    return x + 1


def build_work(n=WORK):
    """The parallel_sum input: the Ints 0 .. n-1."""
    return list(range(n))


def segments(xs, tasks=TASKS):
    """Split `xs` into `tasks` contiguous [lo, hi) segments.

    The bounds are computed the same way in every language, so the segment
    boundaries — and therefore the partial sums — are identical.
    """
    n = len(xs)
    return [(i * n // tasks, (i + 1) * n // tasks) for i in range(tasks)]


def sum_segment(xs, lo, hi):
    return sum(xs[lo:hi])


def spawn_join_checksum(rounds=R_SPAWN, tasks=TASKS):
    total = 0
    for r in range(rounds):
        for i in range(tasks):
            total += bump(r * tasks + i)
    return total


def parallel_sum_checksum(rounds=R_SUM):
    xs = build_work()
    per_round = 0
    for lo, hi in segments(xs):
        per_round += sum_segment(xs, lo, hi)
    return per_round * rounds


CASES = {
    'spawn_join': Case(R_SPAWN * TASKS, spawn_join_checksum(), 'spawn'),
    'parallel_sum': Case(R_SUM * WORK, parallel_sum_checksum(), 'element'),
}
