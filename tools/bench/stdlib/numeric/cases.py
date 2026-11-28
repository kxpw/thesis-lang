"""Case table for the stdlib benchmark: Decimal, BigInt, FloatArray, conversions.

This file is the single source of truth for a module's workload *and* its expected
output. It defines the data builders (imported by `numeric.py`, the reference
implementation) and computes every checksum from the same definitions the four
programs implement — a language that disagrees is wrong, not merely slow.

Each case is `name -> Case(operations, checksum, ops_kind)`. `operations` is the
number of logical operations the interval covers, so a language's total ns divided
by it is the per-operation cost the report prints; `ops_kind` names one operation.

Decimal is the Thesis fixed-point type: four fractional places, exact add, multiply
and divide truncated toward zero at the fourth place (`ROUND_DOWN`), rounding half
away from zero (`ROUND_HALF_UP`). The Python reference uses `decimal.Decimal` with a
precision-50 context, so every fixture below stays exact.
"""

from dataclasses import dataclass
from decimal import Context, Decimal, ROUND_DOWN, ROUND_HALF_UP

N = 4096  # large collection size
R = 16  # passes over the large collection
SCALE = 10000  # Decimal's fixed scale

DECIMAL_CONTEXT = Context(prec=50)
QUANTUM = Decimal('0.0001')


@dataclass(frozen=True)
class Case:
    operations: int
    checksum: int
    ops_kind: str


# ---------- shared data definitions (the .py reference imports these) ----------

def decimal_text_of_unscaled(unscaled):
    """The canonical four-place text of an unscaled Decimal value."""
    sign = '-' if unscaled < 0 else ''
    magnitude = abs(unscaled)
    return f'{sign}{magnitude // SCALE}.{magnitude % SCALE:04d}'


def decimal_from_unscaled(unscaled):
    return Decimal(decimal_text_of_unscaled(unscaled))


def decimal_texts(n=N):
    """N valid decimal texts across [-1e5, 1e5], always exactly four places."""
    return [decimal_text_of_unscaled(((i * 7919) % 2000000001) - 1000000000)
            for i in range(n)]


def decimal_add_operands(n=N):
    left = [decimal_from_unscaled(((i * 7919) % 2000000001) - 1000000000)
            for i in range(n)]
    right = [decimal_from_unscaled(((i * 104729) % 2000000001) - 1000000000)
             for i in range(n)]
    return left, right


def decimal_divisors(n=N):
    """Nonzero divisors with |value| >= 1, so every quotient is well inside range."""
    return [decimal_from_unscaled(((i * 104729) % 1000000) + 10000)
            for i in range(n)]


def decimal_add(left, right):
    return DECIMAL_CONTEXT.add(left, right)


def decimal_mul(left, right):
    product = DECIMAL_CONTEXT.multiply(left, right)
    return product.quantize(QUANTUM, rounding=ROUND_DOWN, context=DECIMAL_CONTEXT)


def decimal_div(left, right):
    quotient = DECIMAL_CONTEXT.divide(left, right)
    return quotient.quantize(QUANTUM, rounding=ROUND_DOWN, context=DECIMAL_CONTEXT)


def decimal_round(value, places):
    if places >= 4:
        return value
    quantum = Decimal(1).scaleb(-places)
    return value.quantize(quantum, rounding=ROUND_HALF_UP, context=DECIMAL_CONTEXT)


def int_from_decimal(value):
    return int(value)


def text_from_decimal(value):
    return format(value, '.4f')


def decimal_digit_sum(text):
    return sum(ord(ch) for ch in text if '0' <= ch <= '9')


# BigInt operands: 25-digit and 13-digit magnitudes, all <= 10^30.
BASE24 = 10 ** 24


def bigint_a(i):
    return BASE24 + i * 1234567890123


def bigint_b(i):
    return 10 ** 12 + i * 7919


def bigint_low(value):
    return value % (10 ** 9)


def bigint_digit_sum(text):
    return sum(ord(ch) - 48 for ch in text if '0' <= ch <= '9')


def bigint_int_values(n=N):
    return [i * 1000003 - 2000000000 for i in range(n)]


# FloatArray and Float/Int fixtures: values are integer-valued or exact binary
# fractions, so every checksum is an exact integer.
def array_values(n=N):
    return [float(i % 128) for i in range(n)]


def set_values(n=N):
    return [float(i % 64) + 0.25 for i in range(n)]


def float_int_values(n=N):
    return [i * 12345 - 1000000 for i in range(n)]


def float_trunc_values(n=N):
    return [i * 0.75 - 2048.0 for i in range(n)]


def float_text_values(n=N):
    """Odd multiples of 1/16 above zero: never integer-valued, always exact."""
    return [(i % 8000) * 0.125 + 0.0625 for i in range(n)]


FLOAT_LITERALS = ('1.5', '-0.125', '3.75', '-2.25', '0.5', '123.875',
                  '-10.625', '0.0625')


def text_to_float_values(n=N):
    return [FLOAT_LITERALS[i % len(FLOAT_LITERALS)] for i in range(n)]


DECIMAL_TEXTS = decimal_texts()
DECIMAL_VALUES = [Decimal(text) for text in DECIMAL_TEXTS]
DEC_LEFT, DEC_RIGHT = decimal_add_operands()
DEC_DIVISORS = decimal_divisors()
BIGINT_VALUES = [bigint_a(i) for i in range(N)]
BIGINT_TEXTS = [str(value) for value in BIGINT_VALUES]
BIGINT_INT_VALUES = bigint_int_values()
ARRAY = array_values()
SET_ARRAY = set_values()
FLOAT_INTS = float_int_values()
FLOAT_TRUNCS = float_trunc_values()
FLOAT_TEXTS = float_text_values()
FLOAT_LITERAL_TEXTS = text_to_float_values()

_ARRAY_SUM = int(sum(ARRAY))
_SLICE_SUM = int(sum(ARRAY[N // 4:(3 * N) // 4]))
_SET_SUM = int(sum(SET_ARRAY))

CASES = {
    'decimal_from_text': Case(N * R, sum(int_from_decimal(x) for x in DECIMAL_VALUES) * R, 'parse'),
    'text_from_decimal': Case(N * R, sum(decimal_digit_sum(text_from_decimal(x)) for x in DECIMAL_VALUES) * R, 'format'),
    'decimal_add': Case(N * R, sum(int_from_decimal(decimal_add(a, b)) for a, b in zip(DEC_LEFT, DEC_RIGHT)) * R, 'add'),
    'decimal_mul': Case(N * R, sum(int_from_decimal(decimal_mul(a, b)) for a, b in zip(DEC_LEFT, DEC_RIGHT)) * R, 'mul'),
    'decimal_div': Case(N * R, sum(int_from_decimal(decimal_div(a, b)) for a, b in zip(DEC_LEFT, DEC_DIVISORS)) * R, 'div'),
    'decimal_round': Case(N * R, sum(int_from_decimal(decimal_round(x, i % 5)) for i, x in enumerate(DEC_LEFT)) * R, 'round'),
    'decimal_compare': Case(N * R, sum(1 for a, b in zip(DEC_LEFT, DEC_RIGHT) if a < b) * R, 'compare'),

    'bigint_from_int': Case(N * R, sum(bigint_int_values()) * R, 'convert'),
    'bigint_from_text': Case(N * R, sum(bigint_low(x) for x in BIGINT_VALUES) * R, 'parse'),
    'text_from_bigint': Case(N * R, sum(decimal_digit_sum(text) for text in BIGINT_TEXTS) * R, 'format'),
    'bigint_add': Case(N * R, sum(bigint_digit_sum(str(bigint_a(i) + bigint_b(i))) for i in range(N)) * R, 'add'),
    'bigint_mul': Case(N * R, sum(bigint_digit_sum(str(bigint_a(i) * bigint_b(i))) for i in range(N)) * R, 'mul'),
    'bigint_div': Case(N * R, sum(bigint_digit_sum(str(bigint_a(i) // bigint_b(i))) for i in range(N)) * R, 'div'),
    'bigint_rem': Case(N * R, sum(bigint_digit_sum(str(bigint_a(i) % bigint_b(i))) for i in range(N)) * R, 'rem'),
    'bigint_negate': Case(N * R, sum(bigint_digit_sum(str(-bigint_a(i))) for i in range(N)) * R, 'negate'),
    'bigint_compare': Case(N * R, sum(1 for i in range(N)
                                       if (bigint_b(i) < bigint_a(i) if i % 2 == 0
                                           else bigint_a(i) < bigint_b(i))) * R, 'compare'),

    'floatarray_new': Case(R, R * N, 'call'),
    'floatarray_from_list': Case(R, sum(int(value) for value in ARRAY) * R, 'call'),
    'floatarray_to_list': Case(R, sum(int(value) for value in ARRAY) * R, 'call'),
    'floatarray_get': Case(N * R, _ARRAY_SUM * R, 'read'),
    'floatarray_set': Case(N * R, _SET_SUM, 'write'),
    'floatarray_slice': Case(R, _SLICE_SUM * R, 'call'),
    'floatarray_sum': Case(R, _ARRAY_SUM * R, 'call'),
    'floatarray_mean': Case(R, (_ARRAY_SUM // N) * R, 'call'),
    'floatarray_bytes_view': Case(R, R * N * 8, 'call'),

    'float_from_int': Case(N * R, sum(int(float(x)) for x in FLOAT_INTS) * R, 'convert'),
    'int_from_float': Case(N * R, sum(int(x) for x in FLOAT_TRUNCS) * R, 'convert'),
    'text_from_float': Case(N * R, sum(decimal_digit_sum(str(x)) for x in FLOAT_TEXTS) * R, 'format'),
    'text_to_float': Case(N * R, sum(int(float(text)) for text in FLOAT_LITERAL_TEXTS) * R, 'parse'),
}
