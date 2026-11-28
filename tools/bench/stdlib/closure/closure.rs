use std::hint::black_box;
use std::time::Instant;

const CALLS: usize = 1_000_000;
const R: usize = 8;
const CAPTURE_K: i64 = 5;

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

/// The higher-order function: call the closure twice.
fn apply_twice<F: Fn(i64) -> i64>(f: F, x: i64) -> i64 {
    f(f(x))
}

/// Pick a closure out of the runtime table and call it. The slot is hidden from
/// the optimizer, and the helper is opaque, so this stays a real indirect call.
#[inline(never)]
fn dyn_call(table: &[&dyn Fn(i64) -> i64; 4], idx: usize, x: i64) -> i64 {
    let chosen = table[black_box(idx) % 4];
    black_box(chosen(black_box(x)))
}

fn run_closure_call() {
    let f = |x: i64| x * 3 + 7;
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        for i in 0..CALLS {
            total += black_box(f(black_box(i as i64)));
        }
    }
    finish(start, 0);
    report("closure_call", 0, total);
}

fn run_closure_capture() {
    let k = CAPTURE_K;
    let f = |x: i64| x + k;
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        for i in 0..CALLS {
            total += black_box(f(black_box(i as i64)));
        }
    }
    finish(start, 1);
    report("closure_capture", 1, total);
}

fn run_closure_higher_order() {
    let f = |x: i64| x * 3 + 7;
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        for i in 0..CALLS {
            total += black_box(apply_twice(black_box(&f), black_box(i as i64)));
        }
    }
    finish(start, 2);
    report("closure_higher_order", 2, total);
}

fn run_closure_dyn() {
    let k0 = 3i64;
    let k1 = 5i64;
    let k2 = 7i64;
    let k3 = 11i64;
    let f0 = move |x: i64| x * k0;
    let f1 = move |x: i64| x * k1;
    let f2 = move |x: i64| x * k2;
    let f3 = move |x: i64| x * k3;
    let table: [&dyn Fn(i64) -> i64; 4] = [&f0, &f1, &f2, &f3];
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        for i in 0..CALLS {
            total += black_box(dyn_call(black_box(&table), black_box(i), black_box(i as i64)));
        }
    }
    finish(start, 3);
    report("closure_dyn", 3, total);
}

fn main() {
    run_closure_call();
    run_closure_capture();
    run_closure_higher_order();
    run_closure_dyn();
}
