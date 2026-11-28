"""Case table for the records benchmark: records, nested records, recursive trees.

This file is the single source of truth for the module's workload *and* its
expected output. It defines the record types, the tree builder, the summation
algorithms and the constants (imported by `records.py`, the reference
implementation) and computes every checksum from the same definitions the four
programs implement — a language that disagrees is wrong, not slow.

Each case is `name -> Case(operations, checksum, ops_kind)`. `operations` is the
number of logical operations the interval covers, so a language's total ns divided
by it is the per-operation cost the report prints; `ops_kind` names one operation.
"""

from dataclasses import dataclass

CALLS = 250_000  # record constructions per pass
RECORD_R = 8  # passes over the record cases
DEPTH = 14  # full binary tree depth: 2**DEPTH leaves, 2**(DEPTH+1)-1 nodes
TREE_R = 16  # passes over the tree cases

LEAVES = 1 << DEPTH
NODES = (1 << (DEPTH + 1)) - 1


@dataclass(frozen=True)
class Case:
    operations: int
    checksum: int
    ops_kind: str


# ---------- shared data definitions (the .py reference imports these) ----------
# Thesis maps these to automatically boxed single-variant enums ("records").
# Python has no such value types, so the same shapes are small slotted classes:
# the workload is the same object construction and field read in both languages.

class Point:
    """Single-variant record with two Int fields: `enum Point(x: Int, y: Int)`."""

    __slots__ = ('x', 'y')

    def __init__(self, x, y):
        self.x = x
        self.y = y


class Inner:
    """Inner record of the nested case."""

    __slots__ = ('value',)

    def __init__(self, value):
        self.value = value


class Outer:
    """Outer record holding one Inner record as a field."""

    __slots__ = ('inner',)

    def __init__(self, inner):
        self.inner = inner


# A recursive tree value: a leaf is its Int; a branch is a (left, right) tuple.
# This mirrors `enum Node { Leaf(value: Int), Branch(left: Node, right: Node) }`,
# where Thesis boxes the recursive fields automatically.

def build_tree(seed, span):
    """Build a full binary tree whose in-order leaves are seed .. seed+span-1."""
    if span == 1:
        return seed
    half = span // 2
    return (build_tree(seed, half), build_tree(seed + half, half))


def tree_sum(node):
    """Sum the leaves of a tree in post-order, so construction order is fixed."""
    if isinstance(node, tuple):
        return tree_sum(node[0]) + tree_sum(node[1])
    return node


# Each timed pass constructs i = 0, 1, ... CALLS-1 exactly once. The programs
# keep the counter's increment opaque at runtime (a `bench_read`-derived 1 in
# Thesis, `black_box`/`//go:noinline` in Rust/Go, plain 1 in Python) so that an
# optimizing compiler cannot fold the fixed-count pure-value loop to a closed
# form and skip the construction the case is meant to measure.

def point_pass(calls=CALLS):
    """Construct `calls` points and read both fields of each."""
    total = 0
    for i in range(calls):
        point = Point(i, i + 1)
        total += point.x + point.y
    return total


def nested_pass(calls=CALLS):
    """Construct `calls` nested records and read the inner field of each."""
    total = 0
    for i in range(calls):
        outer = Outer(Inner(i))
        total += outer.inner.value
    return total


# One pass of each workload is enough to derive an R-pass checksum: every pass
# runs the identical deterministic construction, exactly like the other modules.
_TREE = build_tree(0, LEAVES)
_TREE_SUM = tree_sum(_TREE)
_FIELD_PASS = point_pass()
_NESTED_PASS = nested_pass()

CASES = {
    'record_field': Case(RECORD_R * CALLS, _FIELD_PASS * RECORD_R, 'read'),
    'record_nested': Case(RECORD_R * CALLS, _NESTED_PASS * RECORD_R, 'read'),
    'record_tree_build': Case(TREE_R * NODES, _TREE_SUM * TREE_R, 'construct'),
    'record_tree_walk': Case(TREE_R * NODES, _TREE_SUM * TREE_R, 'iterate'),
}
