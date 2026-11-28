use std::collections::HashMap;
use std::hint::black_box;
use std::time::{Duration, Instant};

const N: usize = 16384;
const R: usize = 16;

fn populated() -> HashMap<usize, usize> {
    let mut map = HashMap::new();
    for i in 0..N {
        map.insert(i, i + 1);
    }
    map
}

fn report(name: &str, elapsed: Duration, checksum: u64) {
    println!("{name} {} {checksum}", elapsed.as_nanos());
}

fn main() {
    let mut sum = 0;
    let start = Instant::now();
    for _ in 0..R {
        for _ in 0..N {
            sum += black_box(HashMap::<usize, usize>::new()).len() as u64;
        }
    }
    report("new_empty", start.elapsed(), sum);

    sum = 0;
    let start = Instant::now();
    for _ in 0..R {
        for i in 0..N {
            sum += black_box(HashMap::from([(i, i + 1)])).len() as u64;
        }
    }
    report("new_single", start.elapsed(), sum);

    sum = 0;
    let mut elapsed = Duration::ZERO;
    for _ in 0..R {
        let start = Instant::now();
        let map = populated();
        elapsed += start.elapsed();
        sum += map.len() as u64;
    }
    report("insert", elapsed, sum);

    let mut map = populated();
    let start = Instant::now();
    for _ in 0..R {
        // Observe the map once per pass so only the final pass isn't sufficient.
        let batch = black_box(&mut map);
        for i in 0..N {
            batch.insert(i, i + 2);
        }
    }
    let elapsed = start.elapsed();
    report("overwrite", elapsed, map.values().map(|&v| v as u64).sum());

    let mut map = populated();
    sum = 0;
    let start = Instant::now();
    for _ in 0..R {
        let batch = black_box(&map);
        for i in 0..N {
            sum += *batch.get(&i).unwrap() as u64;
        }
    }
    report("get_hit", start.elapsed(), sum);

    sum = 0;
    let start = Instant::now();
    for _ in 0..R {
        let batch = black_box(&map);
        for i in N..2 * N {
            sum += batch.get(&i).is_none() as u64;
        }
    }
    report("get_miss", start.elapsed(), sum);

    sum = 0;
    let start = Instant::now();
    for _ in 0..R {
        let batch = black_box(&map);
        for i in 0..N {
            sum += batch.contains_key(&i) as u64;
        }
    }
    report("has_hit", start.elapsed(), sum);

    sum = 0;
    let start = Instant::now();
    for _ in 0..R {
        let batch = black_box(&map);
        for i in N..2 * N {
            sum += !batch.contains_key(&i) as u64;
        }
    }
    report("has_miss", start.elapsed(), sum);

    sum = 0;
    let mut elapsed = Duration::ZERO;
    for _ in 0..R {
        let mut removing = populated();
        let start = Instant::now();
        for i in 0..N {
            removing.remove(&i);
        }
        elapsed += start.elapsed();
        sum += removing.len() as u64;
    }
    report("remove_hit", elapsed, sum);

    let start = Instant::now();
    for _ in 0..R {
        let batch = black_box(&mut map);
        for i in N..2 * N {
            batch.remove(&i);
        }
    }
    let elapsed = start.elapsed();
    report("remove_miss", elapsed, map.len() as u64);

    sum = 0;
    let start = Instant::now();
    for _ in 0..R {
        let batch = black_box(&map);
        for (_, &v) in batch {
            sum += v as u64;
        }
    }
    report("iter", start.elapsed(), sum);

    sum = 0;
    let mut elapsed = Duration::ZERO;
    for _ in 0..R {
        let start = Instant::now();
        let items: Vec<_> = map.keys().copied().collect();
        elapsed += start.elapsed();
        sum += items.into_iter().map(|k| k as u64).sum::<u64>();
    }
    report("keys", elapsed, sum);

    sum = 0;
    let mut elapsed = Duration::ZERO;
    for _ in 0..R {
        let start = Instant::now();
        let items: Vec<_> = map.values().copied().collect();
        elapsed += start.elapsed();
        sum += items.into_iter().map(|v| v as u64).sum::<u64>();
    }
    report("values", elapsed, sum);

    let left = populated();
    let right = populated();
    sum = 0;
    let start = Instant::now();
    for _ in 0..R {
        let (left, right) = black_box((&left, &right));
        sum += (left == right) as u64;
    }
    report("equal", start.elapsed(), sum);
}
