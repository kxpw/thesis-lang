use std::hint::black_box;
use std::time::Instant;

const CALLS: i64 = 250_000;
const RECORD_R: usize = 8;
const DEPTH: i64 = 14;
const TREE_R: usize = 16;
const LEAVES: i64 = 1i64 << DEPTH;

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

// A single-variant enum is the language's record: `enum Point(x: Int, y: Int)`.
#[derive(Clone, Copy)]
struct Point {
    x: i64,
    y: i64,
}

struct Inner {
    value: i64,
}

struct Outer {
    inner: Inner,
}

// Recursive type: `enum Node { Leaf(i64), Branch(Box<Node>, Box<Node>) }`.
enum Node {
    Leaf(i64),
    Branch(Box<Node>, Box<Node>),
}

fn build_tree(seed: i64, span: i64) -> Node {
    if span == 1 {
        Node::Leaf(seed)
    } else {
        let half = span / 2;
        Node::Branch(
            Box::new(build_tree(seed, half)),
            Box::new(build_tree(seed + half, half)),
        )
    }
}

fn tree_sum(node: &Node) -> i64 {
    match node {
        Node::Leaf(value) => *value,
        Node::Branch(left, right) => tree_sum(left) + tree_sum(right),
    }
}

fn run_field() {
    let mut total = 0i64;
    for _ in 0..RECORD_R {
        // An opaque 1 keeps the fixed-count pure-value loop from being folded
        // into a closed form; the loop still visits 0, 1, ... CALLS-1 in order.
        let step = black_box(1i64);
        let start = Instant::now();
        let mut i = 0i64;
        while i < CALLS {
            let point = Point { x: i, y: i + 1 };
            total += point.x + point.y;
            i += step;
        }
        finish(start, 0);
    }
    report("record_field", 0, total);
}

fn run_nested() {
    let mut total = 0i64;
    for _ in 0..RECORD_R {
        let step = black_box(1i64);
        let start = Instant::now();
        let mut i = 0i64;
        while i < CALLS {
            let outer = Outer {
                inner: Inner { value: i },
            };
            total += outer.inner.value;
            i += step;
        }
        finish(start, 1);
    }
    report("record_nested", 1, total);
}

fn run_tree_build() {
    let mut total = 0i64;
    for _ in 0..TREE_R {
        let start = Instant::now();
        let tree = build_tree(0, black_box(LEAVES));
        finish(start, 2);
        total += tree_sum(black_box(&tree));
    }
    report("record_tree_build", 2, total);
}

fn run_tree_walk() {
    let tree = black_box(build_tree(0, LEAVES));
    let mut total = 0i64;
    let start = Instant::now();
    for _ in 0..TREE_R {
        total += tree_sum(black_box(&tree));
    }
    finish(start, 3);
    report("record_tree_walk", 3, total);
}

fn main() {
    run_field();
    run_nested();
    run_tree_build();
    run_tree_walk();
}
