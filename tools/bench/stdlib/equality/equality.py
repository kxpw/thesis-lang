"""Structural equality: the same algorithm and checksum as equality.ths, four languages.

The workload data and expected checksums live in cases.py; this file is the
reference implementation they are computed from. List comparison is the native
list `==`; Result is the small class cases.py defines for Ok/Err over a list and
a field-carrying error enum.
"""

import sys
from time import perf_counter_ns

from cases import (CMP, ROUNDS, VARIANTS, equal_list, equal_result,
                   list_base, list_miss, result_fixtures)

_stage = [0] * 16


def finish(start, stage):
    _stage[stage] += perf_counter_ns() - start


def report(name, stage, checksum):
    print(name, _stage[stage], checksum)


def run_hit():
    a = list_base()
    b = list_base()
    total = 0
    start = perf_counter_ns()
    for _ in range(ROUNDS):
        for _ in range(CMP):
            total += 1 if equal_list(a, b) else 0
    finish(start, 0)
    report('equal_list_hit', 0, total)


def run_miss():
    a = list_base()
    b = list_miss()
    total = 0
    start = perf_counter_ns()
    for _ in range(ROUNDS):
        for _ in range(CMP):
            total += 1 if equal_list(a, b) else 0
    finish(start, 1)
    report('equal_list_miss', 1, total)


def run_result():
    ok_a, ok_b, ok_changed, err_7a, err_7b, err_8, missing_a, missing_b = result_fixtures()
    total = 0
    start = perf_counter_ns()
    for _ in range(ROUNDS):
        for i in range(CMP):
            k = i % VARIANTS
            if k == 0:
                total += 1 if equal_result(ok_a, ok_b) else 0
            elif k == 1:
                total += 1 if equal_result(ok_a, ok_changed) else 0
            elif k == 2:
                total += 1 if equal_result(err_7a, err_7b) else 0
            elif k == 3:
                total += 1 if equal_result(err_7a, err_8) else 0
            elif k == 4:
                total += 1 if equal_result(missing_a, missing_b) else 0
            else:
                total += 1 if equal_result(ok_a, err_7a) else 0
    finish(start, 2)
    report('equal_result', 2, total)


def main():
    run_hit()
    run_miss()
    run_result()


if __name__ == '__main__':
    # The runner reads stdout for timings; only the report goes there.
    main()
    sys.stdout.flush()
