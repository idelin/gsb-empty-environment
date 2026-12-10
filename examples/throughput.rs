//! Streaming throughput check for ten million weighted samples.
//!
//! Run with:
//! `cargo run --release --example throughput -- 10000000`

use std::time::Instant;

use w11_697552d4e9::GeneralMean;

fn next_state(state: &mut u64) -> u64 {
    let mut value = *state;
    value ^= value << 13;
    value ^= value >> 7;
    value ^= value << 17;
    *state = value;
    value
}

fn main() {
    let count = std::env::args()
        .nth(1)
        .and_then(|argument| argument.parse::<u64>().ok())
        .unwrap_or(10_000_000);

    let mut aggregate = GeneralMean::new();
    let mut state = 0x9e37_79b9_7f4a_7c15_u64;
    let started = Instant::now();

    for index in 0..count {
        let random = next_state(&mut state);
        let value = match index % 8 {
            0 => 1e-150,
            1 => 1e150,
            2 => 0.25 + (random % 1_000) as f64 * 0.001,
            3 => 1.0 + (random % 997) as f64 * 0.002,
            4 => 1e-120 + (random % 1_000_000) as f64 * 1e-9,
            5 => 1e120 - (random % 1_000_000) as f64 * 1e114,
            _ => 0.5 + (random % 20_000) as f64 * 0.000_01,
        };
        let weight = match index % 5 {
            0 => 1e-120,
            1 => 1e120,
            2 => 0.5 + (random % 10_000) as f64 * 0.0001,
            _ => 1.0,
        };
        aggregate.add(value, weight).expect("generated samples are valid");
    }

    let elapsed = started.elapsed();
    let means = aggregate.means().expect("aggregate is non-empty");
    let seconds = elapsed.as_secs_f64();
    let samples_per_second = count as f64 / seconds;
    let nanoseconds_per_sample = elapsed.as_nanos() as f64 / count as f64;

    println!("samples: {count}");
    println!("elapsed: {seconds:.6} s");
    println!("throughput: {samples_per_second:.0} samples/s");
    println!("per sample: {nanoseconds_per_sample:.2} ns");
    println!("arithmetic: {:.17e}", means.arithmetic);
    println!("geometric:  {:.17e}", means.geometric);
    println!("harmonic:   {:.17e}", means.harmonic);
    println!(
        "order: harmonic <= geometric <= arithmetic: {}",
        means.harmonic <= means.geometric && means.geometric <= means.arithmetic
    );

    assert!(means.harmonic <= means.geometric);
    assert!(means.geometric <= means.arithmetic);
}
