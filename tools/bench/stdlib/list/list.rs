use std::hint::black_box;
use std::time::Instant;

const N: usize = 16384;
const R: usize = 16;
const M: usize = 16;
const LOOKUPS: usize = 32768;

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

fn sum_ints(xs: &[i64]) -> i64 {
    xs.iter().sum()
}

fn order_sum(xs: &[i64]) -> i64 {
    xs.iter()
        .enumerate()
        .map(|(i, &x)| ((i % 7) as i64) * x)
        .sum()
}

fn sequential(n: usize) -> Vec<i64> {
    (0..n as i64).collect()
}

/// N Ints in [0, n) whose ascending order is not their index order.
fn unsorted(n: usize) -> Vec<i64> {
    let mut state = 12345i64;
    (0..n)
        .map(|_| {
            state = (state * 1103515245 + 12345) % 2147483648;
            state % (n as i64)
        })
        .collect()
}

fn key(x: i64) -> i64 {
    x % 97
}

fn run_append() {
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let xs = sequential(N);
        finish(start, 0);
        total += sum_ints(black_box(&xs));
    }
    report("list_append", 0, total);
}

fn run_get() {
    let xs = sequential(N);
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..R {
        for i in 0..N {
            total += match xs.get(black_box(i)) {
                Some(&value) => value,
                None => -999999,
            };
        }
    }
    finish(start, 1);
    report("list_get", 1, total);
}

fn run_set() {
    let mut xs = sequential(N);
    for _ in 0..R {
        let start = Instant::now();
        for i in 0..N {
            xs[black_box(i)] = (i as i64) + 1;
        }
        finish(start, 2);
    }
    report("list_set", 2, sum_ints(black_box(&xs)));
}

fn run_slice() {
    let xs = sequential(N);
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let part = black_box(&xs[N / 4..(3 * N) / 4]).to_vec();
        finish(start, 3);
        total += sum_ints(&part);
    }
    report("list_slice", 3, total);
}

fn run_concat() {
    let xs = sequential(N);
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut both = Vec::with_capacity(2 * N);
        both.extend_from_slice(black_box(&xs));
        both.extend_from_slice(black_box(&xs));
        finish(start, 4);
        total += sum_ints(&both);
    }
    report("list_concat", 4, total);
}

fn run_reverse() {
    let xs = sequential(N);
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut back = xs.clone();
        back.reverse();
        finish(start, 5);
        total += order_sum(&back);
    }
    report("list_reverse", 5, total);
}

fn run_sort() {
    let xs = unsorted(N);
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut ordered = black_box(&xs).clone();
        ordered.sort_unstable();
        finish(start, 6);
        total += order_sum(&ordered);
    }
    report("list_sort", 6, total);
}

fn run_sort_by() {
    let xs = unsorted(N);
    let mut total = 0i64;
    for _ in 0..R {
        let start = Instant::now();
        let mut ordered = black_box(&xs).clone();
        ordered.sort_by_key(|&x| key(x));
        finish(start, 7);
        total += order_sum(&ordered);
    }
    report("list_sort_by", 7, total);
}

fn run_has_hit() {
    let xs: Vec<i64> = (0..M as i64).collect();
    let xs = black_box(&xs);
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..LOOKUPS {
        if xs.contains(&((i % M) as i64)) {
            total += 1;
        }
    }
    finish(start, 8);
    report("list_has_hit", 8, total);
}

fn run_has_miss() {
    let xs: Vec<i64> = (0..M as i64).collect();
    let xs = black_box(&xs);
    let mut total = 0i64;
    let start = Instant::now();
    for i in 0..LOOKUPS {
        if xs.contains(&((M + i) as i64)) {
            total += 1;
        }
    }
    finish(start, 9);
    report("list_has_miss", 9, total);
}

fn main() {
    run_append();
    run_get();
    run_set();
    run_slice();
    run_concat();
    run_reverse();
    run_sort();
    run_sort_by();
    run_has_hit();
    run_has_miss();
}
