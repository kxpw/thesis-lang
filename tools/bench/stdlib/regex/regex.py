"""Regex built-ins: the same workload and checksums as regex.ths, four languages.

The workload data and expected checksums live in cases.py; this file is the
reference implementation they are computed from. Patterns are compiled once,
outside the timed interval.
"""

import re
import sys
from time import perf_counter_ns

from cases import (DIGITS_TEXT, FIND_PATTERN, LOOKUPS, N, PREFIXED, R,
                   REPLACE_PATTERN, WORD_PATTERN, WORDS)

_stage = [0] * 16

MATCH = re.compile(WORD_PATTERN)
FIND = re.compile(FIND_PATTERN)
REPLACE = re.compile(REPLACE_PATTERN)


def finish(start, stage):
    _stage[stage] += perf_counter_ns() - start


def report(name, stage, checksum):
    print(name, _stage[stage], checksum)


def run_match():
    total = 0
    start = perf_counter_ns()
    for i in range(LOOKUPS):
        if MATCH.fullmatch(WORDS[i % N]) is not None:
            total += 1
    finish(start, 0)
    report('regex_match', 0, total)


def run_find():
    total = 0
    start = perf_counter_ns()
    for i in range(LOOKUPS):
        found = FIND.search(PREFIXED[i % N])
        if found is not None:
            total += found.start() + 1
    finish(start, 1)
    report('regex_find', 1, total)


def run_replace():
    start = perf_counter_ns()
    replaced = [REPLACE.sub('#', DIGITS_TEXT) for _ in range(R)]
    finish(start, 2)
    # Counting codepoints is checksum work, not part of the replace operation.
    total = sum(len(out) for out in replaced)
    report('regex_replace', 2, total)


def main():
    run_match()
    run_find()
    run_replace()


if __name__ == '__main__':
    # The runner reads stdout for timings; only the report goes there.
    main()
    sys.stdout.flush()
