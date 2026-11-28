use std::hint::black_box;
use std::time::Instant;

const N: usize = 16384;
const R: usize = 16;
const LOOKUPS: usize = 32768;
const CHUNK: usize = 64;

const PRESENT_NEEDLE: &str = "needle";
const ABSENT_NEEDLE: &str = "absent";
const PREFIX_HIT: &str = "abcdefghij";
const PREFIX_MISS: &str = "abcdefghik";
const SUFFIX_HIT: &str = "efghijabcd";
const SUFFIX_MISS: &str = "efghijabce";
const TRIMMED: &str = "  abcdefghij \t";

static mut STAGE: [u128; 16] = [0; 16];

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

fn repeat_unit(unit: &str, count: usize) -> String {
    let mut out = String::with_capacity(unit.len() * count);
    for _ in 0..count {
        out.push_str(unit);
    }
    out
}

fn take_chars(text: &str, count: usize) -> String {
    text.chars().take(count).collect()
}

fn blob_text() -> String {
    repeat_unit("a你b好", N / 4)
}

fn ascii_text() -> String {
    take_chars(&repeat_unit("abcdefghij", (N + 9) / 10), N)
}

fn mixed_text() -> String {
    take_chars(&repeat_unit("aBcDeFgHiJ", (N + 9) / 10), N)
}

fn needle_text() -> String {
    take_chars(&repeat_unit(&("x".repeat(90) + "needle" + "yyyyy"), (N + 100) / 101), N)
}

/// BLOB with '\n' after every CHUNK codepoints and after the final chunk.
fn lines_text(blob: &str) -> String {
    let mut out = String::with_capacity(blob.len() + N / CHUNK);
    let mut count = 0usize;
    for ch in blob.chars() {
        out.push(ch);
        count += 1;
        if count % CHUNK == 0 {
            out.push('\n');
        }
    }
    out
}

/// The same chunking separated by ',': every non-final chunk drops its last
/// codepoint so the whole fixture is exactly N codepoints.
fn fields_text(blob: &str) -> String {
    let chars: Vec<char> = blob.chars().collect();
    let mut out = String::with_capacity(N);
    for (index, chunk) in chars.chunks(CHUNK).enumerate() {
        if index > 0 {
            out.push(',');
        }
        let take = if (index + 1) * CHUNK < N { CHUNK - 1 } else { chunk.len() };
        for &ch in &chunk[..take] {
            out.push(ch);
        }
    }
    out
}

fn codepoint_sum(text: &str) -> i64 {
    text.chars().map(|ch| ch as i64).sum()
}

fn digit_sum(text: &str) -> i64 {
    text.bytes()
        .filter(|b| b.is_ascii_digit())
        .map(|b| (b - b'0') as i64)
        .sum()
}

fn run_len(blob: &str) {
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        total += black_box(blob).chars().count() as i64;
    }
    finish(start, 0);
    report("text_len", 0, total);
}

fn run_slice(blob: &str) {
    let mut part = String::new();
    let start = Instant::now();
    for _ in 0..R {
        part = black_box(blob)
            .chars()
            .skip(N / 4)
            .take(N / 2)
            .collect();
    }
    finish(start, 1);
    report("text_slice", 1, codepoint_sum(&part) * R as i64);
}

fn run_contains(needle_blob: &str) {
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..LOOKUPS {
        let needle = if i % 2 == 0 { PRESENT_NEEDLE } else { ABSENT_NEEDLE };
        if black_box(needle_blob).contains(needle) {
            total += 1;
        }
    }
    finish(start, 2);
    report("text_contains", 2, total);
}

fn run_from_int(nums: &[i64]) {
    let mut outs: Vec<String> = Vec::with_capacity(N);
    let start = Instant::now();
    for value in nums {
        outs.push(black_box(*value).to_string());
    }
    finish(start, 3);
    report("text_from_int", 3, outs.iter().map(|s| digit_sum(s)).sum());
}

fn run_to_int(sources: &[String]) {
    let mut total = 0i64;
    let start = Instant::now();
    for text in sources {
        total += black_box(text.as_str()).parse::<i64>().unwrap();
    }
    finish(start, 4);
    report("text_to_int", 4, total);
}

fn run_lines(lines: &str) {
    let mut last: Vec<String> = Vec::new();
    let start = Instant::now();
    for _ in 0..R {
        last = black_box(lines)
            .lines()
            .map(|line| line.to_string())
            .collect();
    }
    finish(start, 5);
    let total: i64 = last.iter().map(|line| line.chars().count() as i64).sum();
    report("text_lines", 5, total * R as i64);
}

fn run_split(fields: &str) {
    let mut parts: Vec<String> = Vec::new();
    let start = Instant::now();
    for _ in 0..R {
        parts = black_box(fields)
            .split(',')
            .map(|part| part.to_string())
            .collect();
    }
    finish(start, 6);
    report("text_split", 6, parts.len() as i64 * R as i64);
}

fn run_join(fields: &str) {
    let parts: Vec<&str> = fields.split(',').collect();
    let mut joined = String::new();
    let start = Instant::now();
    for _ in 0..R {
        joined = black_box(parts.as_slice()).join(",");
    }
    finish(start, 7);
    report("text_join", 7, joined.chars().count() as i64 * R as i64);
}

fn run_trim() {
    let mut last = "";
    let start = Instant::now();
    for _ in 0..N {
        last = black_box(TRIMMED).trim();
    }
    finish(start, 8);
    report("text_trim", 8, last.chars().count() as i64 * N as i64);
}

fn run_starts_with(ascii: &str) {
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..LOOKUPS {
        let prefix = if i % 2 == 0 { PREFIX_HIT } else { PREFIX_MISS };
        if black_box(ascii).starts_with(prefix) {
            total += 1;
        }
    }
    finish(start, 9);
    report("text_starts_with", 9, total);
}

fn run_ends_with(ascii: &str) {
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..LOOKUPS {
        let suffix = if i % 2 == 0 { SUFFIX_HIT } else { SUFFIX_MISS };
        if black_box(ascii).ends_with(suffix) {
            total += 1;
        }
    }
    finish(start, 10);
    report("text_ends_with", 10, total);
}

fn run_find(needle_blob: &str) {
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..LOOKUPS {
        let needle = if i % 2 == 0 { PRESENT_NEEDLE } else { ABSENT_NEEDLE };
        if let Some(at) = black_box(needle_blob).find(needle) {
            total += black_box(&needle_blob[..at]).chars().count() as i64;
        }
    }
    finish(start, 11);
    report("text_find", 11, total);
}

fn run_replace(ascii: &str) {
    let mut last = String::new();
    let start = Instant::now();
    for _ in 0..R {
        last = black_box(ascii).replace("abc", "XYZ");
    }
    finish(start, 12);
    report("text_replace", 12, last.chars().count() as i64 * R as i64);
}

fn run_upper(mixed: &str) {
    let mut last = String::new();
    let start = Instant::now();
    for _ in 0..R {
        last = black_box(mixed).to_uppercase();
    }
    finish(start, 13);
    report("text_upper", 13, codepoint_sum(&last) * R as i64);
}

fn run_lower(mixed: &str) {
    let mut last = String::new();
    let start = Instant::now();
    for _ in 0..R {
        last = black_box(mixed).to_lowercase();
    }
    finish(start, 14);
    report("text_lower", 14, codepoint_sum(&last) * R as i64);
}

fn run_chars(blob: &str) {
    let mut count = 0usize;
    let start = Instant::now();
    for _ in 0..R {
        let chars: Vec<String> = black_box(blob).chars().map(|ch| ch.to_string()).collect();
        count = chars.len();
    }
    finish(start, 15);
    report("text_chars", 15, count as i64 * R as i64);
}

fn main() {
    let blob = blob_text();
    let ascii = ascii_text();
    let mixed = mixed_text();
    let needle_blob = needle_text();
    let lines = lines_text(&blob);
    let fields = fields_text(&blob);
    let nums: Vec<i64> = (0..N).map(|i| i as i64 * 7919 - 5_000_000).collect();
    let sources: Vec<String> = nums.iter().map(|value| value.to_string()).collect();

    run_len(&blob);
    run_slice(&blob);
    run_contains(&needle_blob);
    run_from_int(&nums);
    run_to_int(&sources);
    run_lines(&lines);
    run_split(&fields);
    run_join(&fields);
    run_trim();
    run_starts_with(&ascii);
    run_ends_with(&ascii);
    run_find(&needle_blob);
    run_replace(&ascii);
    run_upper(&mixed);
    run_lower(&mixed);
    run_chars(&blob);
}
