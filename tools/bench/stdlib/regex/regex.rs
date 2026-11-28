use regex::Regex;
use std::hint::black_box;
use std::time::Instant;

const N: usize = 8192;
const R: usize = 16;
const LOOKUPS: usize = 16384;

const WORD_PATTERN: &str = r"^[a-z]+[0-9]+$";
const FIND_PATTERN: &str = r"([a-z]+)-([0-9]+)";
const REPLACE_PATTERN: &str = r"[0-9]+";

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

fn letter(k: usize) -> char {
    (b'a' + (k % 26) as u8) as char
}

fn word(i: usize) -> String {
    format!("item{}{}", letter(i), i)
}

/// `id<x...>: <letter><letter>-<digits> tail`, with a varying prefix width.
fn prefixed(i: usize) -> String {
    let pad = "x".repeat(i % 4);
    format!("id{pad}: {}{}-{} tail", letter(i), letter(i / 26), 1000 + i % 9000)
}

/// A string with four separate digit runs.
fn digits(i: usize) -> String {
    format!("a{}b{}c{}d{}", 10 + i % 90, 100 + i % 900, i % 10, 1 + i % 9)
}

fn digit_text() -> String {
    let mut text = String::new();
    for i in 0..N {
        text.push_str(&digits(i));
    }
    text
}

fn run_match(re: &Regex) {
    let words: Vec<String> = (0..N).map(word).collect();
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..LOOKUPS {
        if black_box(re.is_match(black_box(&words[i % N]))) {
            total += 1;
        }
    }
    finish(start, 0);
    report("regex_match", 0, total);
}

fn run_find(re: &Regex) {
    let prefixed: Vec<String> = (0..N).map(prefixed).collect();
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..LOOKUPS {
        match re.captures(black_box(&prefixed[i % N])) {
            Some(caps) => {
                let whole = caps.get(0).expect("the whole match is always present");
                total += whole.start() as i64 + 1;
            }
            // A missing match is a real result, not an error; it adds nothing.
            None => {}
        }
    }
    finish(start, 1);
    report("regex_find", 1, total);
}

fn run_replace(re: &Regex) {
    let text = digit_text();
    let start = Instant::now();
    let mut outputs = Vec::with_capacity(R);
    for _ in 0..R {
        outputs.push(black_box(re.replace_all(black_box(&text), "#")));
    }
    finish(start, 2);
    // Counting codepoints is checksum work, not part of the replace operation.
    let total: i64 = outputs.iter().map(|out| out.chars().count() as i64).sum();
    report("regex_replace", 2, total);
}

fn main() {
    let match_re = Regex::new(WORD_PATTERN).expect("valid word pattern");
    let find_re = Regex::new(FIND_PATTERN).expect("valid find pattern");
    let replace_re = Regex::new(REPLACE_PATTERN).expect("valid replace pattern");
    run_match(&match_re);
    run_find(&find_re);
    run_replace(&replace_re);
}
