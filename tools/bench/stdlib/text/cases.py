"""Case table for the stdlib Text benchmark: fixtures, workloads, checksums.

This file is the single source of truth for the module's workload *and* its
expected output. The four programs rebuild the fixtures below with the same
definitions; the Python reference implementation is computed from them here.

Fixtures are deliberately ASCII or a fixed CJK mix so that Rust, Go, Python and
Thesis agree on codepoint positions: every fixture repeats a unit and is then
truncated to exactly N codepoints.
"""

from dataclasses import dataclass

N = 16384  # codepoints in the large fixtures
R = 16  # passes over a large fixture
LOOKUPS = 32768  # needle / prefix / suffix probes
CHUNK = 64  # codepoints per line or comma-separated field


@dataclass(frozen=True)
class Case:
    operations: int
    checksum: int
    ops_kind: str


# ---------- shared fixture definitions (the .py reference imports these) ----------

def repeat_to(unit, n=N):
    """Repeat unit and truncate to exactly n codepoints."""
    return (unit * ((n + len(unit) - 1) // len(unit)))[:n]


BLOB_UNIT = 'a你b好'
ASCII_UNIT = 'abcdefghij'
MIXED_UNIT = 'aBcDeFgHiJ'
NEEDLE_UNIT = 'x' * 90 + 'needle' + 'y' * 5

BLOB = repeat_to(BLOB_UNIT)
ASCII = repeat_to(ASCII_UNIT)
MIXED = repeat_to(MIXED_UNIT)
# Every unit keeps its "needle" at offset 90 and is complete before N, so a
# present probe hits at the same codepoint and an absent probe never hits.
NEEDLE_BLOB = repeat_to(NEEDLE_UNIT)

# N Ints: negative for the first ~632 indices, then positive.
NUMS = [i * 7919 - 5_000_000 for i in range(N)]

# BLOB split into 64-codepoint lines, each terminated by '\n' (so 256 lines).
LINES = ''.join(BLOB[i:i + CHUNK] + '\n' for i in range(0, N, CHUNK))
# The same 64-codepoint chunking, separated by ',': every non-final chunk gives
# up its last codepoint to the separator, so the fixture is exactly N codepoints
# and a split/join round trip returns a text of length N (256 parts, 255 commas).
FIELDS = ','.join(
    BLOB[i:i + CHUNK - 1] if i + CHUNK < N else BLOB[i:i + CHUNK]
    for i in range(0, N, CHUNK)
)

PRESENT_NEEDLE = 'needle'
ABSENT_NEEDLE = 'absent'

PREFIX_HIT = 'abcdefghij'
PREFIX_MISS = 'abcdefghik'
# ASCII ends with the partial unit "efghijabcd" (N mod 10 == 4).
SUFFIX_HIT = 'efghijabcd'
SUFFIX_MISS = 'efghijabce'

WORD = ASCII[:10]
TRIMMED = '  ' + WORD + ' \t'

REPLACE_FROM = 'abc'
REPLACE_TO = 'XYZ'


def codepoint_sum(text):
    return sum(ord(ch) for ch in text)


def digit_sum(text):
    return sum(ord(ch) - 48 for ch in text if '0' <= ch <= '9')


def text_lines(text):
    """text_lines: split on '\n', a trailing newline adds no empty line."""
    if text == '':
        return []
    lines = text.split('\n')
    if lines and lines[-1] == '':
        lines.pop()
    return lines


def case_text_len():
    return R * N


def case_text_slice():
    part = BLOB[N // 4:(3 * N) // 4]
    return codepoint_sum(part) * R


def case_text_contains():
    hits = 0
    for i in range(LOOKUPS):
        needle = PRESENT_NEEDLE if i % 2 == 0 else ABSENT_NEEDLE
        hits += 1 if needle in NEEDLE_BLOB else 0
    return hits


def case_text_from_int():
    return sum(digit_sum(str(v)) for v in NUMS)


def case_text_to_int():
    return sum(int(str(v)) for v in NUMS)


def case_text_lines():
    return sum(len(line) for line in text_lines(LINES)) * R


def case_text_split():
    return len(FIELDS.split(',')) * R


def case_text_join():
    return len(','.join(FIELDS.split(','))) * R


def case_text_trim():
    return len(TRIMMED.strip()) * N


def case_text_starts_with():
    hits = 0
    for i in range(LOOKUPS):
        prefix = PREFIX_HIT if i % 2 == 0 else PREFIX_MISS
        hits += 1 if ASCII.startswith(prefix) else 0
    return hits


def case_text_ends_with():
    hits = 0
    for i in range(LOOKUPS):
        suffix = SUFFIX_HIT if i % 2 == 0 else SUFFIX_MISS
        hits += 1 if ASCII.endswith(suffix) else 0
    return hits


def case_text_find():
    total = 0
    for i in range(LOOKUPS):
        needle = PRESENT_NEEDLE if i % 2 == 0 else ABSENT_NEEDLE
        at = NEEDLE_BLOB.find(needle)
        total += at if at >= 0 else 0
    return total


def case_text_replace():
    return len(ASCII.replace(REPLACE_FROM, REPLACE_TO)) * R


def case_text_upper():
    return codepoint_sum(MIXED.upper()) * R


def case_text_lower():
    return codepoint_sum(MIXED.lower()) * R


def case_text_chars():
    total = 0
    for _ in range(R):
        total += len(BLOB)
    return total


CASES = {
    'text_len': Case(R, case_text_len(), 'call'),
    'text_slice': Case(R, case_text_slice(), 'call'),
    'text_contains': Case(LOOKUPS, case_text_contains(), 'lookup'),
    'text_from_int': Case(N, case_text_from_int(), 'format'),
    'text_to_int': Case(N, case_text_to_int(), 'parse'),
    'text_lines': Case(R, case_text_lines(), 'call'),
    'text_split': Case(R, case_text_split(), 'call'),
    'text_join': Case(R, case_text_join(), 'call'),
    'text_trim': Case(N, case_text_trim(), 'call'),
    'text_starts_with': Case(LOOKUPS, case_text_starts_with(), 'lookup'),
    'text_ends_with': Case(LOOKUPS, case_text_ends_with(), 'lookup'),
    'text_find': Case(LOOKUPS, case_text_find(), 'lookup'),
    'text_replace': Case(R, case_text_replace(), 'call'),
    'text_upper': Case(R, case_text_upper(), 'call'),
    'text_lower': Case(R, case_text_lower(), 'call'),
    'text_chars': Case(R, case_text_chars(), 'call'),
}
