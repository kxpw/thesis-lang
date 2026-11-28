use std::collections::{HashMap, HashSet};

const N: i64 = 10_000;
const KEYS: i64 = 5_000;

fn main() {
    let mut m = HashMap::with_capacity(KEYS as usize);
    let mut s = HashSet::with_capacity(KEYS as usize);
    for i in 0..N {
        let k = i % KEYS;
        m.insert(k, i);
        s.insert(k);
    }
    let total: i64 = m.values().sum();
    println!("{}", total + m.len() as i64 * 1_000_000 + s.len() as i64);
}
