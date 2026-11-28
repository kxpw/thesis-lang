"""Set<Int> built-ins: the same algorithm and checksum as set.ths, four languages.

The workload data and expected checksums live in cases.py; this file is the
reference implementation they are computed from.
"""

import sys
from time import perf_counter_ns

from cases import N, R, full_set

_stage = [0] * 16


def finish(start, stage):
    _stage[stage] += perf_counter_ns() - start


def report(name, stage, checksum):
    print(name, _stage[stage], checksum)


def run_new_empty():
    total = 0
    start = perf_counter_ns()
    for _ in range(N * R):
        s = set()
        total += len(s)
    finish(start, 0)
    report('set_new_empty', 0, total)


def run_new_single():
    total = 0
    start = perf_counter_ns()
    for i in range(N * R):
        s = {i % N}
        total += len(s)
    finish(start, 1)
    report('set_new_single', 1, total)


def run_add():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        s = set()
        for i in range(N):
            s.add(i)
        finish(start, 2)
        total += sum(s)
    report('set_add', 2, total)


def run_add_dup():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        s = set()
        for i in range(N):
            s.add(i)
        for i in range(N):
            s.add(i)
        finish(start, 3)
        total += len(s)
    report('set_add_dup', 3, total)


def run_has_hit():
    s = full_set()
    total = 0
    start = perf_counter_ns()
    for i in range(N * R):
        total += 1 if (i % N) in s else 0
    finish(start, 4)
    report('set_has_hit', 4, total)


def run_has_miss():
    s = full_set()
    total = 0
    start = perf_counter_ns()
    for i in range(N * R):
        total += 1 if (N + i) in s else 0
    finish(start, 5)
    report('set_has_miss', 5, total)


def run_remove_hit():
    total = 0
    for _ in range(R):
        s = full_set()
        start = perf_counter_ns()
        for i in range(N):
            s.remove(i)
        finish(start, 6)
        total += len(s)
    report('set_remove_hit', 6, total)


def run_remove_miss():
    s = full_set()
    total = 0
    start = perf_counter_ns()
    for i in range(N * R):
        s.discard(N + i)
    finish(start, 7)
    total = len(s)
    report('set_remove_miss', 7, total)


def run_iter():
    s = full_set()
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        for x in s:
            total += x
    finish(start, 8)
    report('set_iter', 8, total)


def run_equal():
    a = full_set()
    b = full_set()
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        total += 1 if a == b else 0
    finish(start, 9)
    report('set_equal', 9, total)


def main():
    run_new_empty()
    run_new_single()
    run_add()
    run_add_dup()
    run_has_hit()
    run_has_miss()
    run_remove_hit()
    run_remove_miss()
    run_iter()
    run_equal()


if __name__ == '__main__':
    # The runner reads stdout for timings; only the report goes there.
    main()
    sys.stdout.flush()
