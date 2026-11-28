use num_bigint::BigInt;
use num_traits::ToPrimitive;
use std::hint::black_box;
use std::time::Instant;

const N: usize = 4096;
const R: usize = 16;
const SCALE: i128 = 10000;

static mut STAGE: [u128; 32] = [0; 32];

fn finish(start: Instant, slot: usize) {
    let elapsed = start.elapsed().as_nanos();
    unsafe {
        STAGE[slot] += elapsed;
    }
}

fn report(name: &str, slot: usize, checksum: i64) {
    let ns = unsafe { STAGE[slot] };
    println!("{name} {ns} {checksum}");
}

// ---------- Decimal: fixed four-place scaled integer ----------

fn dec_text(unscaled: i128) -> String {
    let sign = if unscaled < 0 { "-" } else { "" };
    let magnitude = unscaled.abs();
    format!("{sign}{}.{:04}", magnitude / SCALE, magnitude % SCALE)
}

fn parse_dec(text: &str) -> i128 {
    let bytes = text.as_bytes();
    let mut at = 0;
    let mut negative = false;
    if at < bytes.len() && (bytes[at] == b'-' || bytes[at] == b'+') {
        negative = bytes[at] == b'-';
        at += 1;
    }
    let mut whole: i128 = 0;
    while at < bytes.len() && bytes[at].is_ascii_digit() {
        whole = whole * 10 + (bytes[at] - b'0') as i128;
        at += 1;
    }
    let mut fraction: i128 = 0;
    let mut places = 0;
    if at < bytes.len() && bytes[at] == b'.' {
        at += 1;
        while at < bytes.len() && bytes[at].is_ascii_digit() {
            fraction = fraction * 10 + (bytes[at] - b'0') as i128;
            places += 1;
            at += 1;
        }
    }
    while places < 4 {
        fraction *= 10;
        places += 1;
    }
    let value = whole * SCALE + fraction;
    if negative { -value } else { value }
}

fn dec_add(left: i128, right: i128) -> i128 {
    left + right
}

fn dec_mul(left: i128, right: i128) -> i128 {
    (left * right) / SCALE
}

fn dec_div(left: i128, right: i128) -> i128 {
    (left * SCALE) / right
}

fn dec_round(value: i128, places: u32) -> i128 {
    if places >= 4 {
        return value;
    }
    let unit = 10i128.pow(4 - places);
    let quotient = value / unit;
    let remainder = value % unit;
    if remainder != 0 && remainder.abs() * 2 >= unit {
        quotient * unit + if value < 0 { -unit } else { unit }
    } else {
        quotient * unit
    }
}

fn int_from_dec(value: i128) -> i64 {
    (value / SCALE) as i64
}

fn ascii_digit_sum(text: &str) -> i64 {
    text.bytes().filter(|b| b.is_ascii_digit()).map(|b| b as i64).sum()
}

fn digit_sum(text: &str) -> i64 {
    text.bytes().filter(|b| b.is_ascii_digit()).map(|b| (b - b'0') as i64).sum()
}

fn dec_left() -> Vec<i128> {
    (0..N)
        .map(|i| ((i as i128 * 7919) % 2000000001) - 1000000000)
        .collect()
}

fn dec_right() -> Vec<i128> {
    (0..N)
        .map(|i| ((i as i128 * 104729) % 2000000001) - 1000000000)
        .collect()
}

fn dec_divisors() -> Vec<i128> {
    (0..N)
        .map(|i| ((i as i128 * 104729) % 1000000) + 10000)
        .collect()
}

fn decimal_texts() -> Vec<String> {
    dec_left().iter().map(|&value| dec_text(value)).collect()
}

fn run_decimal_from_text() {
    let texts = decimal_texts();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut parsed = Vec::with_capacity(N);
        for text in &texts {
            parsed.push(parse_dec(black_box(text)));
        }
        finish(start, 0);
        total += parsed.iter().map(|&value| int_from_dec(value)).sum::<i64>();
    }
    report("decimal_from_text", 0, total);
}

fn run_text_from_decimal() {
    let values = dec_left();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut texts = Vec::with_capacity(N);
        for &value in &values {
            texts.push(dec_text(black_box(value)));
        }
        finish(start, 1);
        total += texts.iter().map(|text| ascii_digit_sum(text)).sum::<i64>();
    }
    report("text_from_decimal", 1, total);
}

fn run_decimal_add() {
    let left = dec_left();
    let right = dec_right();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut results = Vec::with_capacity(N);
        for i in 0..N {
            results.push(dec_add(black_box(left[i]), black_box(right[i])));
        }
        finish(start, 2);
        total += results.iter().map(|&value| int_from_dec(value)).sum::<i64>();
    }
    report("decimal_add", 2, total);
}

fn run_decimal_mul() {
    let left = dec_left();
    let right = dec_right();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut results = Vec::with_capacity(N);
        for i in 0..N {
            results.push(dec_mul(black_box(left[i]), black_box(right[i])));
        }
        finish(start, 3);
        total += results.iter().map(|&value| int_from_dec(value)).sum::<i64>();
    }
    report("decimal_mul", 3, total);
}

fn run_decimal_div() {
    let left = dec_left();
    let divisors = dec_divisors();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut results = Vec::with_capacity(N);
        for i in 0..N {
            results.push(dec_div(black_box(left[i]), black_box(divisors[i])));
        }
        finish(start, 4);
        total += results.iter().map(|&value| int_from_dec(value)).sum::<i64>();
    }
    report("decimal_div", 4, total);
}

fn run_decimal_round() {
    let values = dec_left();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut results = Vec::with_capacity(N);
        for (i, &value) in values.iter().enumerate() {
            results.push(dec_round(black_box(value), (i % 5) as u32));
        }
        finish(start, 5);
        total += results.iter().map(|&value| int_from_dec(value)).sum::<i64>();
    }
    report("decimal_round", 5, total);
}

fn run_decimal_compare() {
    let left = dec_left();
    let right = dec_right();
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        for i in 0..N {
            if black_box(left[i]) < black_box(right[i]) {
                total += 1;
            }
        }
    }
    finish(start, 6);
    report("decimal_compare", 6, total);
}

// ---------- BigInt ----------

fn base24() -> BigInt {
    "1000000000000000000000000".parse::<BigInt>().unwrap()
}

fn bigint_values() -> Vec<BigInt> {
    let base = base24();
    (0..N)
        .map(|i| &base + BigInt::from(i as i64 * 1234567890123i64))
        .collect()
}

fn bigint_right() -> Vec<BigInt> {
    (0..N)
        .map(|i| BigInt::from(1_000_000_000_000i64 + i as i64 * 7919))
        .collect()
}

fn run_bigint_from_int() {
    let values: Vec<i64> = (0..N)
        .map(|i| i as i64 * 1000003 - 2_000_000_000)
        .collect();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut converted = Vec::with_capacity(N);
        for &value in &values {
            converted.push(BigInt::from(black_box(value)));
        }
        finish(start, 7);
        total += converted
            .iter()
            .map(|value| value.to_i64().unwrap())
            .sum::<i64>();
    }
    report("bigint_from_int", 7, total);
}

fn run_bigint_from_text() {
    let texts: Vec<String> = bigint_values().iter().map(|value| value.to_string()).collect();
    let billion = BigInt::from(1_000_000_000i64);
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut parsed = Vec::with_capacity(N);
        for text in &texts {
            parsed.push(black_box(text).parse::<BigInt>().unwrap());
        }
        finish(start, 8);
        total += parsed
            .iter()
            .map(|value| (value % &billion).to_i64().unwrap())
            .sum::<i64>();
    }
    report("bigint_from_text", 8, total);
}

fn run_text_from_bigint() {
    let values = bigint_values();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut texts = Vec::with_capacity(N);
        for value in &values {
            texts.push(black_box(value).to_string());
        }
        finish(start, 9);
        total += texts.iter().map(|text| ascii_digit_sum(text)).sum::<i64>();
    }
    report("text_from_bigint", 9, total);
}

fn run_bigint_add() {
    let left = bigint_values();
    let right = bigint_right();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut results = Vec::with_capacity(N);
        for i in 0..N {
            results.push(black_box(&left[i]) + black_box(&right[i]));
        }
        finish(start, 10);
        total += results.iter().map(|value| digit_sum(&value.to_string())).sum::<i64>();
    }
    report("bigint_add", 10, total);
}

fn run_bigint_mul() {
    let left = bigint_values();
    let right = bigint_right();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut results = Vec::with_capacity(N);
        for i in 0..N {
            results.push(black_box(&left[i]) * black_box(&right[i]));
        }
        finish(start, 11);
        total += results.iter().map(|value| digit_sum(&value.to_string())).sum::<i64>();
    }
    report("bigint_mul", 11, total);
}

fn run_bigint_div() {
    let left = bigint_values();
    let right = bigint_right();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut results = Vec::with_capacity(N);
        for i in 0..N {
            results.push(black_box(&left[i]) / black_box(&right[i]));
        }
        finish(start, 12);
        total += results.iter().map(|value| digit_sum(&value.to_string())).sum::<i64>();
    }
    report("bigint_div", 12, total);
}

fn run_bigint_rem() {
    let left = bigint_values();
    let right = bigint_right();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut results = Vec::with_capacity(N);
        for i in 0..N {
            results.push(black_box(&left[i]) % black_box(&right[i]));
        }
        finish(start, 13);
        total += results.iter().map(|value| digit_sum(&value.to_string())).sum::<i64>();
    }
    report("bigint_rem", 13, total);
}

fn run_bigint_negate() {
    let values = bigint_values();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut results = Vec::with_capacity(N);
        for value in &values {
            results.push(-black_box(value));
        }
        finish(start, 14);
        total += results.iter().map(|value| digit_sum(&value.to_string())).sum::<i64>();
    }
    report("bigint_negate", 14, total);
}

fn bigint_compare(left: &BigInt, right: &BigInt) -> i64 {
    match left.cmp(right) {
        std::cmp::Ordering::Less => -1,
        std::cmp::Ordering::Equal => 0,
        std::cmp::Ordering::Greater => 1,
    }
}

fn run_bigint_compare() {
    let left = bigint_values();
    let right = bigint_right();
    let mut pairs: Vec<(&BigInt, &BigInt)> = Vec::with_capacity(N);
    for i in 0..N {
        if i % 2 == 0 {
            pairs.push((&right[i], &left[i]));
        } else {
            pairs.push((&left[i], &right[i]));
        }
    }
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        for &(first, second) in &pairs {
            if bigint_compare(black_box(first), black_box(second)) == -1 {
                total += 1;
            }
        }
    }
    finish(start, 15);
    report("bigint_compare", 15, total);
}

// ---------- FloatArray ----------

fn array_values() -> Vec<f64> {
    (0..N).map(|i| (i % 128) as f64).collect()
}

fn run_floatarray_new() {
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let values = vec![1.5f64; N];
        finish(start, 16);
        total += black_box(&values).len() as i64;
    }
    report("floatarray_new", 16, total);
}

fn run_floatarray_from_list() {
    let source = array_values();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let values = black_box(&source).clone();
        finish(start, 17);
        total += values.iter().map(|&value| value as i64).sum::<i64>();
    }
    report("floatarray_from_list", 17, total);
}

fn run_floatarray_to_list() {
    let values = array_values();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let out = black_box(&values).clone();
        finish(start, 18);
        total += out.iter().map(|&value| value as i64).sum::<i64>();
    }
    report("floatarray_to_list", 18, total);
}

fn run_floatarray_get() {
    let values = array_values();
    let mut total = 0.0f64;
    let start = Instant::now();
    for _ in 0..R {
        for i in 0..N {
            total += values[black_box(i)];
        }
    }
    finish(start, 19);
    report("floatarray_get", 19, total as i64);
}

fn run_floatarray_set() {
    let mut values = vec![0.0f64; N];
    let start = Instant::now();
    for _ in 0..R {
        for i in 0..N {
            values[black_box(i)] = (i % 64) as f64 + 0.25;
        }
    }
    finish(start, 20);
    report("floatarray_set", 20, values.iter().sum::<f64>() as i64);
}

fn run_floatarray_slice() {
    let values = array_values();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let part = black_box(&values[N / 4..(3 * N) / 4]).to_vec();
        finish(start, 21);
        total += part.iter().sum::<f64>() as i64;
    }
    report("floatarray_slice", 21, total);
}

fn run_floatarray_sum() {
    let values = array_values();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let summed = values.iter().sum::<f64>();
        finish(start, 22);
        total += summed as i64;
    }
    report("floatarray_sum", 22, total);
}

fn run_floatarray_mean() {
    let values = array_values();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mean = values.iter().sum::<f64>() / N as f64;
        finish(start, 23);
        total += mean as i64;
    }
    report("floatarray_mean", 23, total);
}

fn run_floatarray_bytes_view() {
    let values = array_values();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let bytes = black_box(&values[..]).len() * std::mem::size_of::<f64>();
        finish(start, 24);
        total += bytes as i64;
    }
    report("floatarray_bytes_view", 24, total);
}

// ---------- Float / Int conversions ----------

fn float_ints() -> Vec<i64> {
    (0..N).map(|i| i as i64 * 12345 - 1_000_000).collect()
}

fn float_truncs() -> Vec<f64> {
    (0..N).map(|i| i as f64 * 0.75 - 2048.0).collect()
}

fn float_texts() -> Vec<f64> {
    (0..N).map(|i| (i % 8000) as f64 * 0.125 + 0.0625).collect()
}

const FLOAT_LITERALS: [&str; 8] = [
    "1.5", "-0.125", "3.75", "-2.25", "0.5", "123.875", "-10.625", "0.0625",
];

fn run_float_from_int() {
    let ints = float_ints();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut floats = Vec::with_capacity(N);
        for &value in &ints {
            floats.push(black_box(value) as f64);
        }
        finish(start, 25);
        total += floats.iter().map(|&value| value as i64).sum::<i64>();
    }
    report("float_from_int", 25, total);
}

fn run_int_from_float() {
    let values = float_truncs();
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        for &value in &values {
            total += black_box(value) as i64;
        }
    }
    finish(start, 26);
    report("int_from_float", 26, total);
}

fn run_text_from_float() {
    let values = float_texts();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut texts = Vec::with_capacity(N);
        for &value in &values {
            texts.push(format!("{}", black_box(value)));
        }
        finish(start, 27);
        total += texts.iter().map(|text| ascii_digit_sum(text)).sum::<i64>();
    }
    report("text_from_float", 27, total);
}

fn run_text_to_float() {
    let texts: Vec<&str> = (0..N).map(|i| FLOAT_LITERALS[i % FLOAT_LITERALS.len()]).collect();
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut values = Vec::with_capacity(N);
        for text in &texts {
            values.push(black_box(text).parse::<f64>().unwrap());
        }
        finish(start, 28);
        total += values.iter().map(|&value| value as i64).sum::<i64>();
    }
    report("text_to_float", 28, total);
}

fn main() {
    run_decimal_from_text();
    run_text_from_decimal();
    run_decimal_add();
    run_decimal_mul();
    run_decimal_div();
    run_decimal_round();
    run_decimal_compare();
    run_bigint_from_int();
    run_bigint_from_text();
    run_text_from_bigint();
    run_bigint_add();
    run_bigint_mul();
    run_bigint_div();
    run_bigint_rem();
    run_bigint_negate();
    run_bigint_compare();
    run_floatarray_new();
    run_floatarray_from_list();
    run_floatarray_to_list();
    run_floatarray_get();
    run_floatarray_set();
    run_floatarray_slice();
    run_floatarray_sum();
    run_floatarray_mean();
    run_floatarray_bytes_view();
    run_float_from_int();
    run_int_from_float();
    run_text_from_float();
    run_text_to_float();
}
