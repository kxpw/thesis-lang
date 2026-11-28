"""Option/Result: the same algorithm and checksum as option_result.ths, four languages.

The workload definitions and expected checksums live in cases.py; this file is the
reference implementation they are computed from. Option is expressed as `None` for
absence and the bare payload for presence; Result is a `(present, payload)` tuple.
That is the cheapest faithful tag in Python, and it keeps the construction and the
`match` dispatch both inside the timed interval, like the other three languages.
"""

import sys
from time import perf_counter_ns

from cases import CALLS, ERR_VALUE, R, chain, checked, classify

_stage = [0] * 16


def finish(start, stage):
    _stage[stage] += perf_counter_ns() - start


def report(name, stage, checksum):
    print(name, _stage[stage], checksum)


def run_option_match():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        for i in range(CALLS):
            value = classify(i)
            total += 0 if value is None else value
        finish(start, 0)
    report('option_match', 0, total)


def run_result_match():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        for i in range(CALLS):
            present, value = checked(i)
            total += value if present else ERR_VALUE
        finish(start, 1)
    report('result_match', 1, total)


def run_result_chain():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        for i in range(CALLS):
            present, value = chain(i)
            total += value if present else ERR_VALUE
        finish(start, 2)
    report('result_chain', 2, total)


def main():
    run_option_match()
    run_result_match()
    run_result_chain()


if __name__ == '__main__':
    # The runner reads stdout for timings; only the report goes there.
    main()
    sys.stdout.flush()
