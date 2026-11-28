use std::hint::black_box;
use std::time::Instant;

const N: usize = 65536;
const R: usize = 16;

const PATTERN: &str = "abc\u{4f60}\u{597d}";
const ASCII_PATTERN: &str = "abcdefghij";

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

/// The first n codepoints of `pattern` repeated forever.
fn cyclic_text(pattern: &str, n: usize) -> String {
    let chars: Vec<char> = pattern.chars().collect();
    let mut out = String::with_capacity(n * 3);
    for i in 0..n {
        out.push(chars[i % chars.len()]);
    }
    out
}

fn sum_bytes(bytes: &[u8]) -> i64 {
    bytes.iter().map(|&b| b as i64).sum()
}

fn codepoints() -> Vec<u32> {
    (0..N).map(|i| (32 + (i % 0x2000)) as u32).collect()
}

fn run_bytes_at(data: &[u8]) {
    let nbytes = data.len();
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        for i in 0..N {
            let index = black_box(i % nbytes);
            total += match data.get(index) {
                Some(&byte) => byte as i64,
                None => -999999,
            };
        }
    }
    finish(start, 0);
    report("bytes_at", 0, total);
}

fn run_bytes_slice(data: &[u8]) {
    let begin = data.len() / 4;
    let end = data.len() / 2;
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let part = black_box(&data[begin..end]).to_vec();
        finish(start, 1);
        total += sum_bytes(&part);
    }
    report("bytes_slice", 1, total);
}

fn run_bytes_len(data: &[u8]) {
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let nbytes = black_box(data.len());
        finish(start, 2);
        total += nbytes as i64;
    }
    report("bytes_len", 2, total);
}

fn run_text_bytes(text: &str) {
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let bytes = black_box(text.as_bytes().to_vec());
        finish(start, 3);
        total += bytes.len() as i64;
    }
    report("text_bytes", 3, total);
}

fn run_text_from_bytes(data: &[u8]) {
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let text = std::str::from_utf8(black_box(data))
            .expect("fixture bytes are valid UTF-8")
            .to_owned();
        finish(start, 4);
        total += text.chars().count() as i64;
    }
    report("text_from_bytes", 4, total);
}

fn run_text_from_bytes_range(ascii_bytes: &[u8]) {
    let begin = N / 4;
    let end = N / 2;
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let text = std::str::from_utf8(black_box(&ascii_bytes[begin..end]))
            .expect("fixture bytes are valid UTF-8")
            .to_owned();
        finish(start, 5);
        total += text.chars().count() as i64;
    }
    report("text_from_bytes_range", 5, total);
}

fn run_text_from_codepoint(codepoints: &[u32]) {
    let mut total = 0i64;
    let start = Instant::now();
    for &cp in codepoints {
        let c = char::from_u32(black_box(cp)).expect("fixture codepoint is valid");
        // One codepoint out, so the checksum stays the sum of the codepoints.
        total += (cp as i64) * black_box(c.to_string()).chars().count() as i64;
    }
    finish(start, 6);
    report("text_from_codepoint", 6, total);
}

fn main() {
    let text = cyclic_text(PATTERN, N);
    let data = text.clone().into_bytes();
    let ascii = cyclic_text(ASCII_PATTERN, N);
    let ascii_bytes = ascii.into_bytes();
    let cps = codepoints();

    run_bytes_at(&data);
    run_bytes_slice(&data);
    run_bytes_len(&data);
    run_text_bytes(&text);
    run_text_from_bytes(&data);
    run_text_from_bytes_range(&ascii_bytes);
    run_text_from_codepoint(&cps);
}
