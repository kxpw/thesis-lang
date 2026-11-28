"""Numeric built-ins: Decimal, BigInt, FloatArray and Float/Int conversions.

The workload data and expected checksums live in cases.py; this file is the
reference implementation they are computed from. Timed intervals cover only the
operation the case names: fixtures are built before the clock starts and the
checksum is accumulated after the clock stops (except where the checksum *is* the
operation's output, e.g. int_from_float).
"""

import array
import sys
from decimal import Decimal
from time import perf_counter_ns

from cases import (
    ARRAY, BIGINT_INT_VALUES, BIGINT_TEXTS, BIGINT_VALUES, DECIMAL_TEXTS,
    DECIMAL_VALUES, DEC_LEFT, DEC_RIGHT, DEC_DIVISORS, FLOAT_INTS,
    FLOAT_LITERAL_TEXTS, FLOAT_TEXTS, FLOAT_TRUNCS, N, R, bigint_b,
    bigint_digit_sum, bigint_low, decimal_add, decimal_digit_sum, decimal_div,
    decimal_mul, decimal_round, int_from_decimal, text_from_decimal,
)

_stage = [0] * 32


def finish(start, stage):
    _stage[stage] += perf_counter_ns() - start


def report(name, stage, checksum):
    print(name, _stage[stage], checksum)


def run_decimal_from_text():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        parsed = [Decimal(text) for text in DECIMAL_TEXTS]
        finish(start, 0)
        total += sum(int_from_decimal(value) for value in parsed)
    report('decimal_from_text', 0, total)


def run_text_from_decimal():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        texts = [text_from_decimal(value) for value in DECIMAL_VALUES]
        finish(start, 1)
        total += sum(decimal_digit_sum(text) for text in texts)
    report('text_from_decimal', 1, total)


def run_decimal_add():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        results = [decimal_add(left, right)
                   for left, right in zip(DEC_LEFT, DEC_RIGHT)]
        finish(start, 2)
        total += sum(int_from_decimal(value) for value in results)
    report('decimal_add', 2, total)


def run_decimal_mul():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        results = [decimal_mul(left, right)
                   for left, right in zip(DEC_LEFT, DEC_RIGHT)]
        finish(start, 3)
        total += sum(int_from_decimal(value) for value in results)
    report('decimal_mul', 3, total)


def run_decimal_div():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        results = [decimal_div(left, right)
                   for left, right in zip(DEC_LEFT, DEC_DIVISORS)]
        finish(start, 4)
        total += sum(int_from_decimal(value) for value in results)
    report('decimal_div', 4, total)


def run_decimal_round():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        results = [decimal_round(value, i % 5) for i, value in enumerate(DEC_LEFT)]
        finish(start, 5)
        total += sum(int_from_decimal(value) for value in results)
    report('decimal_round', 5, total)


def run_decimal_compare():
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        for left, right in zip(DEC_LEFT, DEC_RIGHT):
            if left < right:
                total += 1
    finish(start, 6)
    report('decimal_compare', 6, total)


def run_bigint_from_int():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        values = [int(value) for value in BIGINT_INT_VALUES]
        finish(start, 7)
        total += sum(values)
    report('bigint_from_int', 7, total)


def run_bigint_from_text():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        parsed = [int(text) for text in BIGINT_TEXTS]
        finish(start, 8)
        total += sum(bigint_low(value) for value in parsed)
    report('bigint_from_text', 8, total)


def run_text_from_bigint():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        texts = [str(value) for value in BIGINT_VALUES]
        finish(start, 9)
        total += sum(decimal_digit_sum(text) for text in texts)
    report('text_from_bigint', 9, total)


def run_bigint_add():
    right = [bigint_b(i) for i in range(N)]
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        results = [left + other for left, other in zip(BIGINT_VALUES, right)]
        finish(start, 10)
        total += sum(bigint_digit_sum(str(value)) for value in results)
    report('bigint_add', 10, total)


def run_bigint_mul():
    right = [bigint_b(i) for i in range(N)]
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        results = [left * other for left, other in zip(BIGINT_VALUES, right)]
        finish(start, 11)
        total += sum(bigint_digit_sum(str(value)) for value in results)
    report('bigint_mul', 11, total)


def run_bigint_div():
    right = [bigint_b(i) for i in range(N)]
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        results = [left // other for left, other in zip(BIGINT_VALUES, right)]
        finish(start, 12)
        total += sum(bigint_digit_sum(str(value)) for value in results)
    report('bigint_div', 12, total)


def run_bigint_rem():
    right = [bigint_b(i) for i in range(N)]
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        results = [left % other for left, other in zip(BIGINT_VALUES, right)]
        finish(start, 13)
        total += sum(bigint_digit_sum(str(value)) for value in results)
    report('bigint_rem', 13, total)


def run_bigint_negate():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        results = [-value for value in BIGINT_VALUES]
        finish(start, 14)
        total += sum(bigint_digit_sum(str(value)) for value in results)
    report('bigint_negate', 14, total)


def bigint_compare(left, right):
    if left < right:
        return -1
    if left > right:
        return 1
    return 0


def run_bigint_compare():
    pairs = [(bigint_b(i), BIGINT_VALUES[i]) if i % 2 == 0
             else (BIGINT_VALUES[i], bigint_b(i)) for i in range(N)]
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        for left, right in pairs:
            if bigint_compare(left, right) == -1:
                total += 1
    finish(start, 15)
    report('bigint_compare', 15, total)


def run_floatarray_new():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        values = array.array('d', [1.5]) * N
        finish(start, 16)
        total += len(values)
    report('floatarray_new', 16, total)


def run_floatarray_from_list():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        values = array.array('d', ARRAY)
        finish(start, 17)
        total += sum(int(value) for value in values)
    report('floatarray_from_list', 17, total)


def run_floatarray_to_list():
    values = array.array('d', ARRAY)
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        out = list(values)
        finish(start, 18)
        total += sum(int(value) for value in out)
    report('floatarray_to_list', 18, total)


def run_floatarray_get():
    values = array.array('d', ARRAY)
    total = 0.0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N):
            total += values[i]
    finish(start, 19)
    report('floatarray_get', 19, int(total))


def run_floatarray_set():
    values = array.array('d', [0.0]) * N
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N):
            values[i] = float(i % 64) + 0.25
    finish(start, 20)
    report('floatarray_set', 20, int(sum(values)))


def run_floatarray_slice():
    values = array.array('d', ARRAY)
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        part = values[N // 4:(3 * N) // 4]
        finish(start, 21)
        total += int(sum(part))
    report('floatarray_slice', 21, total)


def run_floatarray_sum():
    values = array.array('d', ARRAY)
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        summed = sum(values)
        finish(start, 22)
        total += int(summed)
    report('floatarray_sum', 22, total)


def run_floatarray_mean():
    values = array.array('d', ARRAY)
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        mean = sum(values) / N
        finish(start, 23)
        total += int(mean)
    report('floatarray_mean', 23, total)


def run_floatarray_bytes_view():
    values = array.array('d', ARRAY)
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        view = memoryview(values).cast('B')
        finish(start, 24)
        total += len(view)
    report('floatarray_bytes_view', 24, total)


def run_float_from_int():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        floats = [float(value) for value in FLOAT_INTS]
        finish(start, 25)
        total += sum(int(value) for value in floats)
    report('float_from_int', 25, total)


def run_int_from_float():
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        for value in FLOAT_TRUNCS:
            total += int(value)
    finish(start, 26)
    report('int_from_float', 26, total)


def run_text_from_float():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        texts = [str(value) for value in FLOAT_TEXTS]
        finish(start, 27)
        total += sum(decimal_digit_sum(text) for text in texts)
    report('text_from_float', 27, total)


def run_text_to_float():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        floats = [float(text) for text in FLOAT_LITERAL_TEXTS]
        finish(start, 28)
        total += sum(int(value) for value in floats)
    report('text_to_float', 28, total)


def main():
    run_decimal_from_text()
    run_text_from_decimal()
    run_decimal_add()
    run_decimal_mul()
    run_decimal_div()
    run_decimal_round()
    run_decimal_compare()
    run_bigint_from_int()
    run_bigint_from_text()
    run_text_from_bigint()
    run_bigint_add()
    run_bigint_mul()
    run_bigint_div()
    run_bigint_rem()
    run_bigint_negate()
    run_bigint_compare()
    run_floatarray_new()
    run_floatarray_from_list()
    run_floatarray_to_list()
    run_floatarray_get()
    run_floatarray_set()
    run_floatarray_slice()
    run_floatarray_sum()
    run_floatarray_mean()
    run_floatarray_bytes_view()
    run_float_from_int()
    run_int_from_float()
    run_text_from_float()
    run_text_to_float()


if __name__ == '__main__':
    main()
    sys.stdout.flush()
