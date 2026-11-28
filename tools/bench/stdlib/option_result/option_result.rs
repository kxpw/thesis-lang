use std::hint::black_box;
use std::time::Instant;

const CALLS: i64 = 500_000;
const R: usize = 8;

const OPTION_MOD: i64 = 1000;
const RESULT_MOD: i64 = 997;
const CHAIN_MOD: i64 = 1000;
const CHAIN_SECOND_MOD: i64 = 997;
const ERR_VALUE: i64 = 7919;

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

/// The error payload of a failed step.
enum Code {
    Bad,
}

fn classify(n: i64) -> Option<i64> {
    if n % OPTION_MOD == 0 {
        None
    } else {
        Some(n)
    }
}

fn checked(n: i64) -> Result<i64, Code> {
    if n % RESULT_MOD == 0 {
        Err(Code::Bad)
    } else {
        Ok(n)
    }
}

fn chain_first(n: i64) -> Result<i64, Code> {
    if n % CHAIN_MOD == 0 {
        Err(Code::Bad)
    } else {
        Ok(n + 1)
    }
}

fn chain_second(x: i64) -> Result<i64, Code> {
    if x % CHAIN_SECOND_MOD == 0 {
        Err(Code::Bad)
    } else {
        Ok(x * 2)
    }
}

/// Two fallible steps; a failure from the first is passed on unchanged.
fn chain(n: i64) -> Result<i64, Code> {
    match chain_first(n) {
        Err(error) => Err(error),
        Ok(x) => match chain_second(x) {
            Err(error) => Err(error),
            Ok(y) => Ok(y),
        },
    }
}

fn run_option_match() {
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        for i in 0..CALLS {
            total += match classify(black_box(i)) {
                Some(value) => value,
                None => 0,
            };
        }
        finish(start, 0);
    }
    report("option_match", 0, total);
}

fn run_result_match() {
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        for i in 0..CALLS {
            total += match checked(black_box(i)) {
                Ok(value) => value,
                Err(_) => ERR_VALUE,
            };
        }
        finish(start, 1);
    }
    report("result_match", 1, total);
}

fn run_result_chain() {
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        for i in 0..CALLS {
            total += match chain(black_box(i)) {
                Ok(value) => value,
                Err(_) => ERR_VALUE,
            };
        }
        finish(start, 2);
    }
    report("result_chain", 2, total);
}

fn main() {
    run_option_match();
    run_result_match();
    run_result_chain();
}
