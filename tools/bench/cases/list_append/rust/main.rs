const N: usize = 1_000_000;

fn main() {
    let mut xs = Vec::with_capacity(N);
    for i in 0..N as i64 {
        xs.push(i * 7);
    }
    let total: i64 = xs.iter().sum();
    println!("{}", total + xs.len() as i64);
}
