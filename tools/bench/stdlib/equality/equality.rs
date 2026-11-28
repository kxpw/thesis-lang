// Structural equality: the same algorithm and checksum as equality.ths, four languages.
use std::hint::black_box;
use std::time::Instant;

const LIST_N: usize = 512;
const CMP: usize = 2500;
const ROUNDS: usize = 4;
const SMALL_N: usize = 64;
const VARIANTS: usize = 6;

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

/// The shared List<Int> fixture: 1, 4, 7, ...
fn list_base(n: usize) -> Vec<i64> {
    (0..n as i64).map(|i| i * 3 + 1).collect()
}

/// list_base with its last element changed: a scan fails only at the end.
fn list_miss(n: usize) -> Vec<i64> {
    let mut xs = list_base(n);
    *xs.last_mut().expect("non-empty list") += 1;
    xs
}

/// The 64-element Ok payload for the Result case: -100, -95, -90, ...
fn small_base(n: usize) -> Vec<i64> {
    (0..n as i64).map(|i| i * 5 - 100).collect()
}

/// small_base with its last element changed.
fn small_changed(n: usize) -> Vec<i64> {
    let mut xs = small_base(n);
    *xs.last_mut().expect("non-empty list") += 1;
    xs
}

/// Field-carrying error enum compared by the derived structural equality.
#[derive(PartialEq, Debug)]
enum EqError {
    Missing,
    Detail(i64),
}

type Payload = Result<Vec<i64>, EqError>;

fn run_hit() {
    let a = list_base(LIST_N);
    let b = list_base(LIST_N);
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..ROUNDS {
        for _ in 0..CMP {
            if black_box(&a) == black_box(&b) {
                total += 1;
            }
        }
    }
    finish(start, 0);
    report("equal_list_hit", 0, total);
}

fn run_miss() {
    let a = list_base(LIST_N);
    let b = list_miss(LIST_N);
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..ROUNDS {
        for _ in 0..CMP {
            if black_box(&a) == black_box(&b) {
                total += 1;
            }
        }
    }
    finish(start, 1);
    report("equal_list_miss", 1, total);
}

fn run_result() {
    let ok_a: Payload = Ok(small_base(SMALL_N));
    let ok_b: Payload = Ok(small_base(SMALL_N));
    let ok_changed: Payload = Ok(small_changed(SMALL_N));
    let err_7a: Payload = Err(EqError::Detail(7));
    let err_7b: Payload = Err(EqError::Detail(7));
    let err_8: Payload = Err(EqError::Detail(8));
    let missing_a: Payload = Err(EqError::Missing);
    let missing_b: Payload = Err(EqError::Missing);
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..ROUNDS {
        for i in 0..CMP {
            // The pair is chosen from the loop position, so no comparison folds
            // to a constant and every equality branch of the type is exercised.
            let same = match i % VARIANTS {
                0 => black_box(&ok_a) == black_box(&ok_b),
                1 => black_box(&ok_a) == black_box(&ok_changed),
                2 => black_box(&err_7a) == black_box(&err_7b),
                3 => black_box(&err_7a) == black_box(&err_8),
                4 => black_box(&missing_a) == black_box(&missing_b),
                _ => black_box(&ok_a) == black_box(&err_7a),
            };
            if same {
                total += 1;
            }
        }
    }
    finish(start, 2);
    report("equal_result", 2, total);
}

fn main() {
    run_hit();
    run_miss();
    run_result();
}
