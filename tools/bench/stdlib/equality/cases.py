"""Case table for the stdlib equality benchmark: workloads, operations, checksums.

This file is the single source of truth for the module's workload *and* its
expected output. It defines the fixtures (imported by `equality.py`, the
reference implementation) and the comparison algorithms, and computes every
checksum from the same definitions the four programs implement — a language
that disagrees is wrong, not merely slow.

Each case is `name -> Case(operations, checksum, ops_kind)`. `operations` is the
number of logical comparisons the interval covers, so a language's total ns
divided by it is the per-comparison cost the report prints; `ops_kind` names one
operation.
"""

from dataclasses import dataclass

LIST_N = 512  # element count of the two big lists
CMP = 2500  # comparisons per round
ROUNDS = 4  # rounds per case
SMALL_N = 64  # element count of the Ok payload
VARIANTS = 6  # round-robin Result fixture pairs


@dataclass(frozen=True)
class Case:
    operations: int
    checksum: int
    ops_kind: str


# ---------- shared data definitions (the .py reference imports these) ----------

def list_base(n=LIST_N):
    """The shared List<Int> fixture: 1, 4, 7, ..."""
    return [i * 3 + 1 for i in range(n)]


def list_miss(n=LIST_N):
    """list_base with its last element changed: a scan fails only at the end."""
    xs = list_base(n)
    xs[-1] += 1
    return xs


def small_base(n=SMALL_N):
    """The 64-element Ok payload for the Result case: -100, -95, -90, ..."""
    return [i * 5 - 100 for i in range(n)]


def small_changed(n=SMALL_N):
    """small_base with its last element changed."""
    xs = small_base(n)
    xs[-1] += 1
    return xs


class EqError:
    """Field-carrying error enum: Missing, or Detail(code)."""

    __slots__ = ('kind', 'code')
    MISSING = 0
    DETAIL = 1

    def __init__(self, kind, code=0):
        self.kind = kind
        self.code = code

    def __eq__(self, other):
        if not isinstance(other, EqError):
            return NotImplemented
        return self.kind == other.kind and self.code == other.code

    def __repr__(self):
        if self.kind == EqError.MISSING:
            return 'EqError.Missing'
        return f'EqError.Detail({self.code})'


class Result:
    """Result<List<Int>, EqError>: Ok(payload) or Err(error), a small class."""

    __slots__ = ('ok', 'value')

    def __init__(self, ok, value):
        self.ok = ok
        self.value = value

    def __eq__(self, other):
        if not isinstance(other, Result):
            return NotImplemented
        return self.ok == other.ok and self.value == other.value

    def __repr__(self):
        if self.ok:
            return f'Ok({self.value!r})'
        return f'Err({self.value!r})'


def result_fixtures():
    """The eight Results compared round-robin by the Result case.

    Unpacked in this order: ok_a, ok_b, ok_changed, err_7a, err_7b, err_8,
    missing_a, missing_b. Position i compares:
      0 ok_a == ok_b           equal (the whole 64-element list is scanned)
      1 ok_a == ok_changed     unequal (last list element differs)
      2 err_7a == err_7b       equal (Detail field compared)
      3 err_7a == err_8        unequal (Detail field differs)
      4 missing_a == missing_b equal (fieldless variant)
      5 ok_a == err_7a         unequal (Result tag differs)
    """
    return (
        Result(True, small_base()),
        Result(True, small_base()),
        Result(True, small_changed()),
        Result(False, EqError(EqError.DETAIL, 7)),
        Result(False, EqError(EqError.DETAIL, 7)),
        Result(False, EqError(EqError.DETAIL, 8)),
        Result(False, EqError(EqError.MISSING)),
        Result(False, EqError(EqError.MISSING)),
    )


# ---------- comparison algorithms (also the checksum definitions) -------------

def equal_list(a, b):
    """Structural equality of two List<Int>: Python compares lists natively."""
    return a == b


def equal_result(a, b):
    """Structural equality of Result<List<Int>, EqError>: tag, then payload."""
    return a == b


def _count_list_hit():
    a = list_base()
    b = list_base()
    return sum(1 for _ in range(ROUNDS) for _ in range(CMP) if equal_list(a, b))


def _count_list_miss():
    a = list_base()
    b = list_miss()
    return sum(1 for _ in range(ROUNDS) for _ in range(CMP) if equal_list(a, b))


def _count_result():
    ok_a, ok_b, ok_changed, err_7a, err_7b, err_8, missing_a, missing_b = result_fixtures()
    count = 0
    for _ in range(ROUNDS):
        for i in range(CMP):
            k = i % VARIANTS
            if k == 0:
                same = equal_result(ok_a, ok_b)
            elif k == 1:
                same = equal_result(ok_a, ok_changed)
            elif k == 2:
                same = equal_result(err_7a, err_7b)
            elif k == 3:
                same = equal_result(err_7a, err_8)
            elif k == 4:
                same = equal_result(missing_a, missing_b)
            else:
                same = equal_result(ok_a, err_7a)
            if same:
                count += 1
    return count


CASES = {
    'equal_list_hit': Case(CMP * ROUNDS, _count_list_hit(), 'compare'),
    'equal_list_miss': Case(CMP * ROUNDS, _count_list_miss(), 'compare'),
    'equal_result': Case(CMP * ROUNDS, _count_result(), 'compare'),
}
