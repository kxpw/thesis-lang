use serde_json::Value;
use std::{env, fs, time::Instant};

fn main() {
    let args: Vec<_> = env::args().collect();
    let mode = &args[1][..];
    let src = fs::read(&args[2]).unwrap();
    let n: usize = args[3].parse().unwrap();
    let verify = args.get(4).is_some_and(|s| s == "verify");
    let parsed = if mode == "text" {
        serde_json::from_slice(&src).unwrap()
    } else {
        Value::Null
    };
    let mut last = Value::Null;
    let mut encoded = Vec::new();
    let mut good = 0;
    let mut step = |count| {
        for _ in 0..count {
            match mode {
                "parse" => last = serde_json::from_slice(std::hint::black_box(&src)).unwrap(),
                "text" => encoded = serde_json::to_vec(std::hint::black_box(&parsed)).unwrap(),
                "round" => {
                    let v: Value = serde_json::from_slice(std::hint::black_box(&src)).unwrap();
                    let decoded: Value =
                        serde_json::from_slice(&serde_json::to_vec(&v).unwrap()).unwrap();
                    good += usize::from(v == decoded);
                }
                "reject" => {
                    good += usize::from(
                        serde_json::from_slice::<Value>(std::hint::black_box(&src)).is_err(),
                    )
                }
                _ => panic!("unknown mode"),
            }
            std::hint::black_box((&last, &encoded));
        }
    };
    step(2);
    let start = Instant::now();
    step(n);
    let elapsed = start.elapsed().as_nanos();
    println!("{elapsed}");
    match mode {
        "parse" if verify => println!("{}", serde_json::to_string(&last).unwrap()),
        "text" if verify => println!("{}", std::str::from_utf8(&encoded).unwrap()),
        "round" => {
            assert_eq!(good, n + 2);
            println!("ok");
        }
        "reject" => {
            assert_eq!(good, n + 2);
            println!("rejected");
        }
        _ => {}
    }
}
