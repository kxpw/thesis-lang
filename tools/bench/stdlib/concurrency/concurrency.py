"""Concurrency: the same algorithms and checksums as concurrency.ths, four languages.

The workload data and expected checksums live in cases.py; this file is the
reference implementation they are computed from.

Python threads are limited by the GIL, so `parallel_sum` adds no throughput here
while `spawn_join` still pays real thread-creation cost. That is reported as-is:
the algorithm is not changed to work around it.
"""

import sys
import threading
from time import perf_counter_ns

from cases import R_SPAWN, R_SUM, TASKS, build_work, bump, segments

_stage = [0] * 16


def finish(start, stage):
    _stage[stage] += perf_counter_ns() - start


def report(name, stage, checksum):
    print(name, _stage[stage], checksum)


def _bump_into(results, index, x):
    results[index] = bump(x)


def _sum_into(results, index, part):
    results[index] = sum(part)


def _join_all(threads):
    for thread in threads:
        thread.join()


def run_spawn_join():
    total = 0
    for r in range(R_SPAWN):
        results = [0] * TASKS
        threads = []
        start = perf_counter_ns()
        for i in range(TASKS):
            thread = threading.Thread(target=_bump_into, args=(results, i, r * TASKS + i))
            threads.append(thread)
            thread.start()
        _join_all(threads)
        part = 0
        for i in range(TASKS):
            part += results[i]
        finish(start, 0)
        total += part
    report('spawn_join', 0, total)


def run_parallel_sum():
    xs = build_work()  # the input is built outside the timed interval
    parts = [xs[lo:hi] for lo, hi in segments(xs)]  # segments too
    total = 0
    for _ in range(R_SUM):
        results = [0] * TASKS
        threads = []
        start = perf_counter_ns()
        for i in range(TASKS):
            thread = threading.Thread(target=_sum_into, args=(results, i, parts[i]))
            threads.append(thread)
            thread.start()
        _join_all(threads)
        part = 0
        for i in range(TASKS):
            part += results[i]
        finish(start, 1)
        total += part
    report('parallel_sum', 1, total)


def main():
    run_spawn_join()
    run_parallel_sum()


if __name__ == '__main__':
    # The runner reads stdout for timings; only the report goes there.
    main()
    sys.stdout.flush()
