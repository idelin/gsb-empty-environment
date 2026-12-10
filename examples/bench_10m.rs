//! Throughput check for the zero-dependency streaming TE hot path.
//!
//! Run with:
//! `cargo run --release --example bench_10m`

use std::time::Instant;

use w11_df208c5128::TransferEntropy;

fn lcg(state: &mut u64) -> u64 {
    *state = state
        .wrapping_mul(6_364_136_223_846_793_005)
        .wrapping_add(1_442_695_040_888_963_407);
    *state
}

fn main() {
    let samples = 10_000_000_usize;
    let mut te = TransferEntropy::<u64>::new(1, 1).expect("valid history");
    let mut x_state = 0x1234_5678_9abc_def0_u64;
    let mut y_state = 0x0fed_cba9_8765_4321_u64;

    // Warm up allocator and branch predictors without timing the warmup loop.
    for _ in 0..1_000 {
        let x = (lcg(&mut x_state) >> 33) & 1;
        let y = (lcg(&mut y_state) >> 33) & 1;
        te.push(x, y);
    }

    let start = Instant::now();
    for _ in 0..samples {
        let x = (lcg(&mut x_state) >> 33) & 1;
        let y = (lcg(&mut y_state) >> 33) & 1;
        te.push(x, y);
    }
    let elapsed = start.elapsed();
    let report = te.report();
    let seconds = elapsed.as_secs_f64();

    println!(
        "samples={samples} elapsed={elapsed:?} throughput={:.2} M samples/s te_nats={:.9} nonnegative={}",
        samples as f64 / seconds / 1_000_000.0,
        report.te_nats,
        report.te_nats >= 0.0,
    );

    assert!(report.te_nats.is_finite());
    assert!(report.te_nats >= 0.0);
}
