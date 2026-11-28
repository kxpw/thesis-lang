use std::collections::HashSet;
use std::hint::black_box;
use std::time::Instant;

const N: usize = 16384;
const R: usize = 16;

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

fn full_set(n: usize) -> HashSet<usize> {
    (0..n).collect()
}

fn sum_set(s: &HashSet<usize>) -> i64 {
    s.iter().map(|&x| x as i64).sum()
}

fn run_new_empty() {
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..N * R {
        let s: HashSet<usize> = HashSet::new();
        total += s.len() as i64;
        black_box(&s);
    }
    finish(start, 0);
    report("set_new_empty", 0, total);
}

fn run_new_single() {
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..N * R {
        let s: HashSet<usize> = HashSet::from([i % N]);
        total += s.len() as i64;
        black_box(&s);
    }
    finish(start, 1);
    report("set_new_single", 1, total);
}

fn run_add() {
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut s: HashSet<usize> = HashSet::new();
        for i in 0..N {
            s.insert(i);
        }
        finish(start, 2);
        total += sum_set(&s);
    }
    report("set_add", 2, total);
}

fn run_add_dup() {
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut s: HashSet<usize> = HashSet::new();
        for i in 0..N {
            s.insert(i);
        }
        for i in 0..N {
            s.insert(i);
        }
        finish(start, 3);
        total += s.len() as i64;
    }
    report("set_add_dup", 3, total);
}

fn run_has_hit() {
    let s = full_set(N);
    let s = black_box(&s);
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..N * R {
        if s.contains(&(i % N)) {
            total += 1;
        }
    }
    finish(start, 4);
    report("set_has_hit", 4, total);
}

fn run_has_miss() {
    let s = full_set(N);
    let s = black_box(&s);
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..N * R {
        if s.contains(&(N + i)) {
            total += 1;
        }
    }
    finish(start, 5);
    report("set_has_miss", 5, total);
}

fn run_remove_hit() {
    let mut total = 0i64;
    for _ in 0..R {
        let mut s = full_set(N);
        let start = Instant::now();
        for i in 0..N {
            s.remove(&i);
        }
        finish(start, 6);
        total += s.len() as i64;
    }
    report("set_remove_hit", 6, total);
}

fn run_remove_miss() {
    let mut s = full_set(N);
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..N * R {
        s.remove(&(N + i));
    }
    finish(start, 7);
    total += s.len() as i64;
    report("set_remove_miss", 7, total);
}

fn run_iter() {
    let s = full_set(N);
    let s = black_box(&s);
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        for &x in s.iter() {
            total += x as i64;
        }
    }
    finish(start, 8);
    report("set_iter", 8, total);
}

fn run_equal() {
    let a = full_set(N);
    let b = full_set(N);
    let a = black_box(&a);
    let b = black_box(&b);
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        if a == b {
            total += 1;
        }
    }
    finish(start, 9);
    report("set_equal", 9, total);
}

fn main() {
    run_new_empty();
    run_new_single();
    run_add();
    run_add_dup();
    run_has_hit();
    run_has_miss();
    run_remove_hit();
    run_remove_miss();
    run_iter();
    run_equal();
}
