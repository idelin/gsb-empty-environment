use w11_697552d4e9::{
    DiagnosticKind, GeneralMean, MeanError, ZeroPolicy,
};

fn close(actual: f64, expected: f64, tolerance: f64) -> bool {
    if expected == 0.0 {
        return actual == 0.0;
    }
    (actual - expected).abs() <= tolerance * expected.abs()
}

#[test]
fn public_api_produces_exact_basic_means() {
    let mut aggregate = GeneralMean::new();
    aggregate.add_sample((2.0_f64, 1.0_f64)).unwrap();
    aggregate.add_sample((4.0_f64, 3.0_f64)).unwrap();

    let means = aggregate.result().unwrap();
    assert!(close(means.arithmetic, 3.5, 1e-15));
    assert!(close(means.geometric, 128.0_f64.powf(0.25), 1e-14));
    assert!(close(means.harmonic, 3.2, 1e-15));
    assert!(means.harmonic <= means.geometric);
    assert!(means.geometric <= means.arithmetic);
}

#[test]
fn homogeneity_holds_across_extreme_scaling() {
    let samples = extreme_samples(400);
    let baseline = GeneralMean::from_weighted(samples.iter().copied())
        .unwrap()
        .means()
        .unwrap();

    for factor in [1e-120_f64, 1e-60, 0.37, 2.0, 9.25, 1e60, 1e120] {
        let scaled = samples
            .iter()
            .map(|&(value, weight)| (value * factor, weight))
            .collect::<Vec<_>>();
        let means = GeneralMean::from_weighted(scaled).unwrap().means().unwrap();

        assert!(close(means.geometric, baseline.geometric * factor, 1e-10));
        assert!(close(means.harmonic, baseline.harmonic * factor, 1e-10));
        assert!(means.harmonic <= means.geometric);
        assert!(means.geometric <= means.arithmetic);
    }
}

#[test]
fn arbitrary_tree_merge_matches_stream() {
    let samples = extreme_samples(1000);
    let expected = GeneralMean::from_weighted(samples.iter().copied())
        .unwrap()
        .means()
        .unwrap();

    let shards = samples
        .chunks(137)
        .map(|chunk| GeneralMean::from_weighted(chunk.iter().copied()).unwrap())
        .collect::<Vec<_>>();

    let mut sequential = GeneralMean::new();
    for shard in &shards {
        sequential += shard;
    }
    let sequential = sequential.means().unwrap();
    assert!(close(sequential.geometric, expected.geometric, 1e-12));
    assert!(close(sequential.harmonic, expected.harmonic, 1e-12));

    let tree = merge_tree(&shards).means().unwrap();
    assert!(close(tree.arithmetic, expected.arithmetic, 1e-12));
    assert!(close(tree.geometric, expected.geometric, 1e-12));
    assert!(close(tree.harmonic, expected.harmonic, 1e-12));
}

#[test]
fn diagnostics_are_structured_and_bounded() {
    let mut aggregate = GeneralMean::with_policy(ZeroPolicy::Reject);
    let error = aggregate.add(0.0, 1.0).unwrap_err();
    assert!(matches!(error, MeanError::ZeroValueRejected { .. }));
    assert_eq!(aggregate.diagnostics().count(DiagnosticKind::ZeroValue), 1);

    for _ in 0..100 {
        let _ = aggregate.add(f64::NAN, 1.0);
    }
    assert_eq!(aggregate.diagnostics().count(DiagnosticKind::InvalidSample), 100);
    assert!(aggregate.diagnostics().recent().count() <= 16);
    assert!(aggregate.diagnostics().latest().is_some());
}

#[test]
fn zero_and_zero_weight_do_not_divide() {
    let mut aggregate = GeneralMean::new();
    aggregate.add(0.0, 1e-300).unwrap();
    aggregate.add(0.0, 1e300).unwrap();
    aggregate.add(2.0, 1.0).unwrap();
    let means = aggregate.means().unwrap();
    assert_eq!(means.geometric, 0.0);
    assert_eq!(means.harmonic, 0.0);
    assert!(means.arithmetic.is_finite());

    let mut only_zero_weight = GeneralMean::new();
    only_zero_weight.add(1e150, 0.0).unwrap();
    assert!(only_zero_weight.means().is_err());
}

fn merge_tree(shards: &[GeneralMean]) -> GeneralMean {
    assert!(!shards.is_empty());
    if shards.len() == 1 {
        return shards[0].clone();
    }
    let middle = shards.len() / 2;
    merge_tree(&shards[..middle]).merged(&merge_tree(&shards[middle..]))
}

fn extreme_samples(count: usize) -> Vec<(f64, f64)> {
    let mut state = 0x243f_6a88_85a3_08d3_u64;
    let mut random = || {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        state as f64 / u64::MAX as f64
    };
    (0..count)
        .map(|_| {
            let value = 10f64.powf(-140.0 + 280.0 * random());
            let weight = 10f64.powf(-120.0 + 240.0 * random());
            (value, weight)
        })
        .collect()
}
