use std::time::Instant;

const TASKS: usize = 8;
const R_SPAWN: usize = 32;
const R_SUM: usize = 8;
const WORK: usize = 1_000_000;
const SEG: usize = WORK / TASKS;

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

fn bump(x: i64) -> i64 {
    x + 1
}

/// One round: spawn TASKS tasks, join them in index order, add the results.
fn spawn_round(base: i64) -> i64 {
    let mut handles = Vec::with_capacity(TASKS);
    for i in 0..TASKS {
        let value = base + i as i64;
        handles.push(std::thread::spawn(move || bump(value)));
    }
    let mut total = 0i64;
    for handle in handles {
        total += handle.join().unwrap();
    }
    total
}

fn seg_sum(xs: &[i64]) -> i64 {
    xs.iter().sum()
}

/// One round: spawn TASKS tasks, each adding up one segment, join in index order,
/// then add the partial sums.
fn sum_round(parts: &[&'static [i64]]) -> i64 {
    let mut handles = Vec::with_capacity(parts.len());
    for part in parts {
        let part = *part;
        handles.push(std::thread::spawn(move || seg_sum(part)));
    }
    let mut total = 0i64;
    for handle in handles {
        total += handle.join().unwrap();
    }
    total
}

fn run_spawn_join() {
    let mut total = 0i64;
    for r in 0..R_SPAWN {
        let start = Instant::now();
        let part = spawn_round((r * TASKS) as i64);
        finish(start, 0);
        total += part;
    }
    report("spawn_join", 0, total);
}

fn run_parallel_sum() {
    // The input is built outside the timed interval. It is leaked once so that
    // `std::thread::spawn` (which requires 'static captures) can borrow a
    // segment without copying it into the task.
    let data: &'static [i64] = Box::leak((0..WORK as i64).collect::<Vec<i64>>().into_boxed_slice());
    let mut parts: Vec<&'static [i64]> = Vec::with_capacity(TASKS);
    for i in 0..TASKS {
        parts.push(&data[i * SEG..(i + 1) * SEG]);
    }
    let mut total = 0i64;
    for _ in 0..R_SUM {
        let start = Instant::now();
        let part = sum_round(&parts);
        finish(start, 1);
        total += part;
    }
    report("parallel_sum", 1, total);
}

fn main() {
    run_spawn_join();
    run_parallel_sum();
}
