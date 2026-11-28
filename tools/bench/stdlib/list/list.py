"""List built-ins: the same algorithm and checksum as list.ths, four languages.

The workload data and expected checksums live in cases.py; this file is the
reference implementation they are computed from.
"""

import contextlib
import sys
from time import perf_counter_ns

from cases import M, N, LOOKUPS, R, key_of, order_sum, sequential, sum_ints, unsorted

_stage = [0] * 16


def finish(start, stage):
    _stage[stage] += perf_counter_ns() - start


def report(name, stage, checksum):
    print(name, _stage[stage], checksum)


def run_append():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        xs = sequential()
        finish(start, 0)
        total += sum_ints(xs)
    report('list_append', 0, total)


def run_get():
    xs = sequential()
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N):
            total += xs[i] if i < len(xs) else -999999
    finish(start, 1)
    report('list_get', 1, total)


def run_set():
    xs = sequential()
    for _ in range(R):
        start = perf_counter_ns()
        for i in range(N):
            xs[i] = i + 1
        finish(start, 2)
    report('list_set', 2, sum_ints(xs))


def run_slice():
    xs = sequential()
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        part = xs[N // 4:(3 * N) // 4]
        finish(start, 3)
        total += sum_ints(part)
    report('list_slice', 3, total)


def run_concat():
    xs = sequential()
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        both = xs + xs
        finish(start, 4)
        total += sum_ints(both)
    report('list_concat', 4, total)


def run_reverse():
    xs = sequential()
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        back = xs[::-1]
        finish(start, 5)
        total += order_sum(back)
    report('list_reverse', 5, total)


def run_sort():
    xs = unsorted()
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        ordered = sorted(xs)
        finish(start, 6)
        total += order_sum(ordered)
    report('list_sort', 6, total)


def run_sort_by():
    xs = unsorted()
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        ordered = sorted(xs, key=key_of)
        finish(start, 7)
        total += order_sum(ordered)
    report('list_sort_by', 7, total)


def run_has_hit():
    xs = list(range(M))
    total = 0
    start = perf_counter_ns()
    for i in range(LOOKUPS):
        total += 1 if (i % M) in xs else 0
    finish(start, 8)
    report('list_has_hit', 8, total)


def run_has_miss():
    xs = list(range(M))
    total = 0
    start = perf_counter_ns()
    for i in range(LOOKUPS):
        total += 1 if (M + i) in xs else 0
    finish(start, 9)
    report('list_has_miss', 9, total)


def main():
    run_append()
    run_get()
    run_set()
    run_slice()
    run_concat()
    run_reverse()
    run_sort()
    run_sort_by()
    run_has_hit()
    run_has_miss()


if __name__ == '__main__':
    # The runner reads stdout for timings; only the report goes there.
    main()
    sys.stdout.flush()
