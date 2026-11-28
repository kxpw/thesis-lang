"""Closure and higher-order calls: the same algorithm and checksum in four languages.

The workload definitions and expected checksums live in cases.py; this file is the
reference implementation they are computed from.
"""

import sys
from time import perf_counter_ns

from cases import (CALLS, CAPTURE_K, R, apply_twice, call_from_table,
                   make_captured, make_direct, make_dyn_table)

_stage = [0] * 16


def finish(start, stage):
    _stage[stage] += perf_counter_ns() - start


def report(name, stage, checksum):
    print(name, _stage[stage], checksum)


def run_closure_call():
    f = make_direct()
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(CALLS):
            total += f(i)
    finish(start, 0)
    report('closure_call', 0, total)


def run_closure_capture():
    k = CAPTURE_K
    f = make_captured(k)
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(CALLS):
            total += f(i)
    finish(start, 1)
    report('closure_capture', 1, total)


def run_closure_higher_order():
    f = make_direct()
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(CALLS):
            total += apply_twice(f, i)
    finish(start, 2)
    report('closure_higher_order', 2, total)


def run_closure_dyn():
    table = make_dyn_table()
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(CALLS):
            total += call_from_table(table, i)
    finish(start, 3)
    report('closure_dyn', 3, total)


def main():
    run_closure_call()
    run_closure_capture()
    run_closure_higher_order()
    run_closure_dyn()


if __name__ == '__main__':
    # The runner reads stdout for timings; only the report goes here.
    main()
    sys.stdout.flush()
