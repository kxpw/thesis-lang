"""Case table for the stdlib benchmark: Bytes and Text<->Bytes workloads.

This file is the single source of truth for a module's workload *and* its expected
output. It defines the data builders (imported by `bytes.py`, the reference
implementation) and computes every checksum from the same definitions the four
programs implement - a language that disagrees is wrong, not merely slow.

Fixtures are built by cycling a pattern over codepoints, so they are exactly N
codepoints in every language (N is not a multiple of either pattern length; the
pattern is truncated in the middle of a cycle, not padded). The UTF-8 byte length
of DATA is therefore derived from the codepoints, and every implementation reads
the same bytes.
"""

from dataclasses import dataclass

N = 65536  # fixture size in codepoints / elements
R = 16  # passes over the large fixture

PATTERN = 'abc\u4f60\u597d'  # 5 codepoints, 9 UTF-8 bytes per full cycle
ASCII_PATTERN = 'abcdefghij'  # 10 codepoints, 10 UTF-8 bytes per cycle


@dataclass(frozen=True)
class Case:
    operations: int
    checksum: int
    ops_kind: str


# ---------- shared data definitions (the .py reference imports these) ----------

def cyclic_text(pattern, n):
    """The first n codepoints of pattern repeated forever."""
    return (pattern * (n // len(pattern) + 1))[:n]


TEXT = cyclic_text(PATTERN, N)
DATA = TEXT.encode('utf-8')  # 117964 bytes for N = 65536
ASCII = cyclic_text(ASCII_PATTERN, N)
ASCII_BYTES = ASCII.encode('ascii')

CODEPOINTS = [32 + (i % 0x2000) for i in range(N)]
CODEPOINT_SUM = sum(CODEPOINTS)

_LEN = len(DATA)
_SLICE = DATA[_LEN // 4:_LEN // 2]
_AT_SUM = sum(DATA[i % _LEN] for i in range(N))
_SLICE_SUM = sum(_SLICE)

CASES = {
    'bytes_at': Case(N * R, _AT_SUM * R, 'read'),
    'bytes_slice': Case(R, _SLICE_SUM * R, 'call'),
    'bytes_len': Case(R, _LEN * R, 'call'),
    'text_bytes': Case(R, _LEN * R, 'call'),
    'text_from_bytes': Case(R, N * R, 'call'),
    'text_from_bytes_range': Case(R, (N // 4) * R, 'call'),
    'text_from_codepoint': Case(N, CODEPOINT_SUM, 'call'),
}
