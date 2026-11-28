"""Case table for the stdlib Option/Result benchmark: workloads, operations, checksums.

This file is the single source of truth for the module's workload *and* its expected
output. It defines the workload functions (imported by `option_result.py`, the
reference implementation) and computes every checksum from the same definitions the
four programs implement — a language that disagrees is wrong, not merely slow.

The three cases are the three costs an Option/Result representation pays:

* `option_match`  — construct an `Option<Int>` and dispatch on its tag in a `match`;
* `result_match`  — construct a `Result<Int, Code>` and read the `Ok` payload;
* `result_chain`  — propagate a failure through two chained fallible steps.

Every branch is decided by the loop counter (`n % 1000`, `n % 997`), so no case can
be folded into an empty loop and every sum below depends on real payloads.

Each case is `name -> Case(operations, checksum, ops_kind)`. `operations` is the
number of logical operations the interval covers, so a language's total ns divided
by it is the per-operation cost the report prints; `ops_kind` names one operation.
"""

from dataclasses import dataclass

CALLS = 500_000  # calls per pass; every call constructs one Option or Result
R = 8  # passes per case

OPTION_MOD = 1000  # classify(n) is None exactly when n % OPTION_MOD == 0
RESULT_MOD = 997  # checked(n) is Err exactly when n % RESULT_MOD == 0
CHAIN_MOD = 1000  # chain's first step fails on the classify stride
CHAIN_SECOND_MOD = 997  # chain's second step fails on the checked stride
ERR_VALUE = 7919  # fixed contribution of an Err arm (prime: never aliases a payload)

# The `Code.Bad` tag the Err arm carries. In Python an enum is not worth its cost
# per construction; the other three languages use a real one-variant enum and the
# checksums never inspect the payload, so the tag value is irrelevant to them.
BAD = 1


@dataclass(frozen=True)
class Case:
    operations: int
    checksum: int
    ops_kind: str


# ---------- workload definitions (the four programs implement exactly these) ----------
#
# Each language represents the tagged value the way it natively would: Thesis and
# Rust use their own Option/Result, Go uses an explicit tag struct, and Python uses
# None for absence and a (present, payload) tuple for Result. Only the arithmetic
# below is shared, so the checksums are comparable across all four.

def classify(n):
    """None when n % OPTION_MOD == 0, otherwise the payload n."""
    return None if n % OPTION_MOD == 0 else n


def checked(n):
    """(True, n) unless n % RESULT_MOD == 0, where it is (False, BAD)."""
    return (False, BAD) if n % RESULT_MOD == 0 else (True, n)


def chain_first(n):
    """First fallible step: (True, n + 1) unless n % CHAIN_MOD == 0."""
    return (False, BAD) if n % CHAIN_MOD == 0 else (True, n + 1)


def chain_second(x):
    """Second fallible step: (True, 2 * x) unless x % CHAIN_SECOND_MOD == 0."""
    return (False, BAD) if x % CHAIN_SECOND_MOD == 0 else (True, 2 * x)


def chain(n):
    """Two fallible steps; a failure from the first is passed on by name."""
    first = chain_first(n)
    if not first[0]:
        return (False, BAD)
    second = chain_second(first[1])
    if not second[0]:
        return (False, BAD)
    return (True, second[1])


# ---------- one pass of each case (identical every pass, so a case is R passes) ----------

def option_pass():
    """Construct an Option per call, match it, sum the Some payloads."""
    total = 0
    for i in range(CALLS):
        value = classify(i)
        total += 0 if value is None else value
    return total


def result_pass():
    """Construct a Result per call, match it; Err contributes ERR_VALUE."""
    total = 0
    for i in range(CALLS):
        present, value = checked(i)
        total += value if present else ERR_VALUE
    return total


def chain_pass():
    """Run the two-step chain per call; an Err contributes ERR_VALUE."""
    total = 0
    for i in range(CALLS):
        present, value = chain(i)
        total += value if present else ERR_VALUE
    return total


# Every pass repeats the same loop, exactly like the four programs' `for _ in 0..R`.
CASES = {
    'option_match': Case(R * CALLS, R * option_pass(), 'match'),
    'result_match': Case(R * CALLS, R * result_pass(), 'match'),
    'result_chain': Case(R * CALLS, R * chain_pass(), 'chain'),
}
