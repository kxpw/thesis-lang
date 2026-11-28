use std::collections::HashMap;

const N: i64 = 10_000;
const KEYS: i64 = 5_000;

fn main() {
    let mut m = HashMap::with_capacity(KEYS as usize);
    for i in 0..N {
        let k = i % KEYS;
        m.insert(k, i);
    }
    let total: i64 = m.values().sum();
    println!("{}", total + m.len() as i64 * 1_000_000);
}
