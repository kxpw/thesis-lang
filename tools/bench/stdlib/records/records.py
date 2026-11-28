"""Records/enums: the same algorithm and checksum as records.ths, four languages.

The record types, tree builder, workload constants and expected checksums live in
cases.py; this file is the reference implementation they are computed from.
"""

import sys
from time import perf_counter_ns

from cases import CALLS, LEAVES, RECORD_R, TREE_R, Inner, Outer, Point, build_tree, tree_sum

_stage = [0] * 16


def finish(start, stage):
    _stage[stage] += perf_counter_ns() - start


def report(name, stage, checksum):
    print(name, _stage[stage], checksum)


def run_field():
    total = 0
    for _ in range(RECORD_R):
        # `step` mirrors the opaque 1 the compiled languages use; Python has no
        # optimizing compiler, so it is simply 1. The loop still visits 0..CALLS-1.
        step = 1
        start = perf_counter_ns()
        i = 0
        while i < CALLS:
            point = Point(i, i + 1)
            total += point.x + point.y
            i += step
        finish(start, 0)
    report('record_field', 0, total)


def run_nested():
    total = 0
    for _ in range(RECORD_R):
        # See run_field: the compiled languages use an opaque step of 1.
        step = 1
        start = perf_counter_ns()
        i = 0
        while i < CALLS:
            outer = Outer(Inner(i))
            total += outer.inner.value
            i += step
        finish(start, 1)
    report('record_nested', 1, total)


def run_tree_build():
    total = 0
    for _ in range(TREE_R):
        start = perf_counter_ns()
        tree = build_tree(0, LEAVES)
        finish(start, 2)
        total += tree_sum(tree)
    report('record_tree_build', 2, total)


def run_tree_walk():
    tree = build_tree(0, LEAVES)
    total = 0
    start = perf_counter_ns()
    for _ in range(TREE_R):
        total += tree_sum(tree)
    finish(start, 3)
    report('record_tree_walk', 3, total)


def main():
    run_field()
    run_nested()
    run_tree_build()
    run_tree_walk()


if __name__ == '__main__':
    # The runner reads stdout for timings; only the report goes there.
    main()
    sys.stdout.flush()
