use std::f64::consts::LN_2;

use w11_df208c5128::{merge_shards, Config, TransferEntropy};

struct XorShift64 {
    state: u64,
}

impl XorShift64 {
    fn new(seed: u64) -> Self {
        Self { state: seed | 1 }
    }

    fn next_u64(&mut self) -> u64 {
        let mut x = self.state;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.state = x;
        x
    }

    fn bit(&mut self) -> u64 {
        self.next_u64() & 1
    }

    fn modulo(&mut self, modulus: u64) -> u64 {
        self.next_u64() % modulus
    }
}

fn independent_pairs(count: usize, seed: u64) -> Vec<(u64, u64)> {
    let mut rng = XorShift64::new(seed);
    (0..count).map(|_| (rng.bit(), rng.bit())).collect()
}

#[test]
fn constant_both_series_returns_exact_zero() {
    let mut te = TransferEntropy::<u64>::default();
    for _ in 0..10_000 {
        te.update(7, 9);
    }

    assert_eq!(te.transition_count(), 9_999);
    assert_eq!(te.te_nats(), 0.0);
    assert_eq!(te.te_bits(), 0.0);
    assert_eq!(te.te(), 0.0);
    assert_eq!(te.te_bias_corrected(), 0.0);
}

#[test]
fn constant_destination_or_source_returns_zero() {
    let mut constant_y = TransferEntropy::<u64>::new(2, 1).unwrap();
    for index in 0..5_000u64 {
        constant_y.push(index % 5, 42);
    }
    assert_eq!(constant_y.te_nats(), 0.0);

    let mut constant_x = TransferEntropy::<u64>::new(1, 2).unwrap();
    for index in 0..5_000u64 {
        constant_x.push(42, index % 7);
    }
    assert_eq!(constant_x.te_nats(), 0.0);
}

#[test]
fn empty_and_warmup_only_inputs_do_not_panic() {
    let empty = TransferEntropy::<u32>::new(4, 4).unwrap();
    assert_eq!(empty.te_nats(), 0.0);
    assert_eq!(empty.transition_count(), 0);

    let mut warmup = TransferEntropy::<u32>::new(4, 4).unwrap();
    warmup.push(1, 2);
    warmup.push(3, 4);
    assert_eq!(warmup.te_nats(), 0.0);
    assert_eq!(warmup.transition_count(), 0);

    warmup.push(5, 6);
    assert!(warmup.te_nats() >= 0.0);
}

#[test]
fn independent_binary_process_converges_to_zero_and_is_nonnegative() {
    let pairs = independent_pairs(100_000, 0x1234_5678_9abc_def0);
    let mut te = TransferEntropy::<u64>::new(1, 1).unwrap();
    te.push_slice(&pairs);

    let report = te.report();
    assert!(report.te_nats >= 0.0);
    assert!(report.te_nats < 0.02, "TE was {}", report.te_nats);
    assert!(report.bias_corrected_nats >= 0.0);

    let corrected = te.te_bias_corrected();
    assert!(corrected >= 0.0);
    assert!(corrected <= report.te);
}

#[test]
fn independent_multi_history_process_has_small_bias() {
    let pairs = independent_pairs(60_000, 0x0fed_cba9_8765_4321);
    let mut te = TransferEntropy::<u64>::new(2, 2).unwrap();
    te.push_slice(&pairs);

    let report = te.report();
    assert!(report.te_nats >= 0.0);
    assert!(report.te_nats < 0.05, "TE was {}", report.te_nats);
    assert!(report.miller_madow_bias_nats > 0.0);
}

#[test]
fn delayed_source_produces_strong_positive_transfer_entropy() {
    let count = 20_000;
    let mut rng = XorShift64::new(0x517c_c1b7_2722_0a95);
    let source: Vec<u64> = (0..count).map(|_| rng.bit()).collect();

    let mut te = TransferEntropy::<u64>::new(1, 1).unwrap();
    for time in 0..count {
        let destination = if time == 0 { 0 } else { source[time - 1] };
        te.push(source[time], destination);
    }

    assert!(te.te_nats() > 0.60, "TE nats was {}", te.te_nats());
    assert!(te.te_bits() > 0.86, "TE bits was {}", te.te_bits());
}

#[test]
fn global_positive_weight_scaling_is_invariant() {
    let pairs = independent_pairs(5_000, 0x7777_1111_2222_3333);
    let mut unit_weight = TransferEntropy::<u64>::new(1, 1).unwrap();
    unit_weight.push_slice(&pairs);

    for scale in [2_u64, 3, 10, 100] {
        let mut scaled = TransferEntropy::<u64>::new(1, 1).unwrap();
        for &(x, y) in &pairs {
            scaled.push_weighted(x, y, scale);
        }

        assert_eq!(
            scaled.te_nats(),
            unit_weight.te_nats(),
            "weight scale {scale} changed TE"
        );
        assert_eq!(
            scaled.report().joint_cells,
            unit_weight.report().joint_cells
        );
    }
}

#[test]
fn contiguous_shard_merge_matches_one_pass_for_many_splits() {
    let count = 3_000;
    let mut rng = XorShift64::new(0xabcdef_0123_4567_89);
    let pairs: Vec<(u64, u64)> =
        (0..count).map(|_| (rng.modulo(4), rng.modulo(3))).collect();

    let mut full = TransferEntropy::<u64>::new(2, 3).unwrap();
    full.push_slice(&pairs);
    let full_report = full.report();

    for split in [0_usize, 1, 2, 3, 4, 5, 7, 64, 1_000, 2_999] {
        let mut left = TransferEntropy::<u64>::new(2, 3).unwrap();
        left.push_slice(&pairs[..split]);
        let mut right = TransferEntropy::<u64>::new(2, 3).unwrap();
        right.push_slice(&pairs[split..]);

        left.merge_contiguous(&right)
            .unwrap_or_else(|error| panic!("merge at {split}: {error}"));
        let merged = left.report();

        assert_eq!(
            left.transition_count(),
            full.transition_count(),
            "transition count mismatch at split {split}"
        );
        assert_eq!(merged.joint_cells, full_report.joint_cells, "joint cells at {split}");
        assert_eq!(
            merged.context_cells,
            full_report.context_cells,
            "context cells at {split}"
        );
        assert!(
            (merged.te_nats - full_report.te_nats).abs() < 1e-10,
            "TE mismatch at split {split}: {} vs {}",
            merged.te_nats,
            full_report.te_nats
        );
    }
}

#[test]
fn merge_shards_restores_all_boundaries_and_weighted_scaling() {
    let count = 4_000;
    let pairs = {
        let mut rng = XorShift64::new(0x1357_9bdf_2468_ace0);
        (0..count)
            .map(|time| {
                let x = rng.bit();
                let y = if time == 0 { rng.bit() } else { x ^ rng.bit() };
                (x, y)
            })
            .collect::<Vec<_>>()
    };

    let mut full = TransferEntropy::<u64>::new(1, 2).unwrap();
    for &(x, y) in &pairs {
        full.push_weighted(x, y, 3);
    }

    let shards = pairs
        .chunks(123)
        .map(|chunk| {
            let mut shard = TransferEntropy::<u64>::new(1, 2).unwrap();
            for &(x, y) in chunk {
                shard.push_weighted(x, y, 3);
            }
            shard
        })
        .collect::<Vec<_>>();

    let merged = merge_shards(shards).expect("ordered shards merge");
    let merged_report = merged.report();
    let full_report = full.report();

    assert_eq!(merged.transition_count(), full.transition_count());
    assert_eq!(merged.weighted_total(), full.weighted_total());
    assert_eq!(merged_report.joint_cells, full_report.joint_cells);
    assert!(
        (merged_report.te_nats - full_report.te_nats).abs() < 1e-10,
        "merged {} vs full {}",
        merged_report.te_nats,
        full_report.te_nats
    );
}

#[test]
fn shape_mismatch_is_rejected() {
    let mut left = TransferEntropy::<u64>::new(1, 1).unwrap();
    let right = TransferEntropy::<u64>::new(2, 1).unwrap();
    assert!(left.merge_contiguous(&right).is_err());
}

#[test]
fn configured_bits_unit_is_natural_value_divided_by_ln_two() {
    let pairs = independent_pairs(20_000, 0xdead_beef_cafe_babe);
    let mut nats = TransferEntropy::<u64>::new(1, 1).unwrap();
    nats.push_slice(&pairs);

    let mut bits = TransferEntropy::with_config(Config::bits(1, 1).unwrap());
    bits.push_slice(&pairs);

    assert!((bits.te() - nats.te_nats() / LN_2).abs() < 1e-12);
    assert_eq!(bits.te_bits(), nats.te_bits());
}
