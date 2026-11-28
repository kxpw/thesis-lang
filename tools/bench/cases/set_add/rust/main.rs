use std::collections::HashSet;

const N: i64 = 10_000;
const KEYS: i64 = 5_000;

fn main() {
    let mut s = HashSet::with_capacity(KEYS as usize);
    for i in 0..N {
        let k = i % KEYS;
        s.insert(k);
    }
    println!("{}", s.len());
}
