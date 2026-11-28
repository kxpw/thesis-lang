"""Case table for the stdlib benchmark: regex_match / regex_find / regex_replace.

The workload data and expected checksums live here; `<module>.py` imports them and
the four implementations mirror these builders. All fixtures are ASCII so that
codepoint and byte indexing cannot disagree.

Each case is `name -> Case(operations, checksum, ops_kind)`. `operations` is the
number of logical operations the interval covers, so a language's total ns divided
by it is the per-operation cost the report prints; `ops_kind` names one operation.
"""

import re
from dataclasses import dataclass

N = 8192  # number of fixture strings
R = 16  # passes over the large text (regex_replace)
LOOKUPS = 16384  # indexed calls over the fixture strings

WORD_PATTERN = r'^[a-z]+[0-9]+$'
FIND_PATTERN = r'([a-z]+)-([0-9]+)'
REPLACE_PATTERN = r'[0-9]+'

ALPHABET = 'abcdefghijklmnopqrstuvwxyz'


@dataclass(frozen=True)
class Case:
    operations: int
    checksum: int
    ops_kind: str


# ---------- shared data definitions (the .py reference imports these) ----------

def letter(k):
    return ALPHABET[k % 26]


def word(i):
    """`item<letter><i>`: lowercase letters followed by digits."""
    return 'item' + letter(i) + str(i)


def prefixed(i):
    """`id<x...>: <letter><letter>-<digits> tail`, with a varying prefix width."""
    prefix = 'id' + 'x' * (i % 4) + ': '
    return (prefix + letter(i) + letter(i // 26) + '-' + str(1000 + i % 9000)
            + ' tail')


def digits(i):
    """A string with four separate digit runs."""
    return ('a' + str(10 + i % 90) + 'b' + str(100 + i % 900)
            + 'c' + str(i % 10) + 'd' + str(1 + i % 9))


WORDS = [word(i) for i in range(N)]
PREFIXED = [prefixed(i) for i in range(N)]
DIGITS = [digits(i) for i in range(N)]
DIGITS_TEXT = ''.join(DIGITS)


def match_checksum():
    pattern = re.compile(WORD_PATTERN)
    return sum(1 for i in range(LOOKUPS) if pattern.fullmatch(WORDS[i % N]))


def find_checksum():
    pattern = re.compile(FIND_PATTERN)
    total = 0
    for i in range(LOOKUPS):
        found = pattern.search(PREFIXED[i % N])
        if found is not None:  # every fixture matches; None must not be silently scored
            total += found.start() + 1
    return total


def replace_checksum():
    pattern = re.compile(REPLACE_PATTERN)
    replaced = pattern.sub('#', DIGITS_TEXT)
    return R * len(replaced)


CASES = {
    'regex_match': Case(LOOKUPS, match_checksum(), 'match'),
    'regex_find': Case(LOOKUPS, find_checksum(), 'find'),
    'regex_replace': Case(R, replace_checksum(), 'replace'),
}
