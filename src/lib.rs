//! Zero-dependency streaming weighted generalized-mean aggregation.
//!
//! The crate maintains constant-size scaled moments rather than multiplying
//! samples.  It supports incremental insertion, merging arbitrary binary tree
//! shards, structured diagnostics, and guaranteed ordered mean outputs.

#![forbid(unsafe_code)]

mod diagnostic;
mod error;
mod scaled;

pub use diagnostic::{Diagnostic, DiagnosticKind, Diagnostics, RecentDiagnostics, Severity};
pub use error::{InvalidSampleKind, MeanError};
use scaled::{decompose_f64, ScaledSum};

/// Policy for mathematically defined zero-valued ratio samples.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum ZeroPolicy {
    /// Include zero samples.  Any positive-weight zero forces G and H to zero.
    #[default]
    Propagate,
    /// Ignore zero values and their weights, retaining the positive samples.
    Ignore,
    /// Reject zero values with [`MeanError::ZeroValueRejected`].
    Reject,
}

/// The three standard weighted means produced by the aggregator.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Means {
    /// Weighted arithmetic mean `Σ wᵢxᵢ / Σ wᵢ`.
    pub arithmetic: f64,
    /// Weighted geometric mean `exp(Σ wᵢ ln xᵢ / Σ wᵢ)`.
    pub geometric: f64,
    /// Weighted harmonic mean `Σ wᵢ / Σ (wᵢ / xᵢ)`.
    pub harmonic: f64,
}

/// Information about numerical ordering enforcement.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct OrderingReport {
    /// Whether the raw estimates already satisfied H ≤ G ≤ A.
    pub raw_order_ok: bool,
    /// Number of pairwise projections applied (`0`, `1`, or `2`).
    pub corrections: u8,
    /// Largest absolute raw ordering violation.
    pub max_absolute_violation: f64,
}

impl OrderingReport {
    /// Returns `true` if no rounding correction was necessary.
    pub fn uncorrected(self) -> bool {
        self.corrections == 0
    }
}

/// One weighted sample.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Sample {
    /// Positive or zero ratio value.
    pub value: f64,
    /// Non-negative weight; zero weights are ignored.
    pub weight: f64,
}

impl Sample {
    /// Create a weighted sample.
    pub fn new(value: f64, weight: f64) -> Self {
        Self { value, weight }
    }

    /// Create an unweighted sample with weight `1`.
    pub fn unweighted(value: f64) -> Self {
        Self { value, weight: 1.0 }
    }
}

impl From<(f64, f64)> for Sample {
    fn from((value, weight): (f64, f64)) -> Self {
        Self::new(value, weight)
    }
}

impl From<f64> for Sample {
    fn from(value: f64) -> Self {
        Self::unweighted(value)
    }
}

/// Streaming weighted arithmetic/geometric/harmonic mean accumulator.
///
/// All moment sums use binary exponent scaling.  The aggregate therefore does
/// not multiply the raw ratios and remains finite for inputs from `1e-150`
/// through `1e150`, and in practice for the full finite `f64` positive range.
///
/// The state size is independent of the number of observed samples.
#[derive(Debug, Clone)]
pub struct GeneralMean {
    policy: ZeroPolicy,
    weights: ScaledSum,
    weighted_values: ScaledSum,
    weighted_logs: ScaledSum,
    weighted_reciprocals: ScaledSum,
    zero_weights: ScaledSum,
    min_value: f64,
    max_value: f64,
    observed: u64,
    sample_count: u64,
    positive_count: u64,
    zero_count: u64,
    zero_weight_count: u64,
    rejected_count: u64,
    diagnostics: Diagnostics,
}

/// Concise alias for a streaming shard/accumulator.
pub type MeanAccumulator = GeneralMean;
/// Concise alias for a mergeable shard summary.
pub type ShardSummary = GeneralMean;

impl Default for GeneralMean {
    fn default() -> Self {
        Self::new()
    }
}

impl GeneralMean {
    /// Create an accumulator using [`ZeroPolicy::Propagate`].
    pub fn new() -> Self {
        Self::with_policy(ZeroPolicy::Propagate)
    }

    /// Create an accumulator with an explicit zero-value policy.
    pub fn with_policy(policy: ZeroPolicy) -> Self {
        Self {
            policy,
            weights: ScaledSum::ZERO,
            weighted_values: ScaledSum::ZERO,
            weighted_logs: ScaledSum::ZERO,
            weighted_reciprocals: ScaledSum::ZERO,
            zero_weights: ScaledSum::ZERO,
            min_value: f64::INFINITY,
            max_value: f64::NEG_INFINITY,
            observed: 0,
            sample_count: 0,
            positive_count: 0,
            zero_count: 0,
            zero_weight_count: 0,
            rejected_count: 0,
            diagnostics: Diagnostics::default(),
        }
    }

    /// Current zero-value policy.
    pub fn policy(&self) -> ZeroPolicy {
        self.policy
    }

    /// Structured diagnostic log and counters.
    pub fn diagnostics(&self) -> &Diagnostics {
        &self.diagnostics
    }

    /// Number of raw `add` calls, including rejected and ignored samples.
    pub fn observed_count(&self) -> u64 {
        self.observed
    }

    /// Number of samples represented by the current moment state.
    pub fn sample_count(&self) -> u64 {
        self.sample_count
    }

    /// Number of strictly positive samples included in the moments.
    pub fn positive_count(&self) -> u64 {
        self.positive_count
    }

    /// Number of zero-valued observations seen under the active policy.
    pub fn zero_count(&self) -> u64 {
        self.zero_count
    }

    /// Number of zero-weight samples ignored.
    pub fn zero_weight_count(&self) -> u64 {
        self.zero_weight_count
    }

    /// Number of invalid or policy-rejected samples.
    pub fn rejected_count(&self) -> u64 {
        self.rejected_count
    }

    /// Number of represented samples.
    pub fn len(&self) -> u64 {
        self.sample_count
    }

    /// Returns `true` when no effective sample is present.
    pub fn is_empty(&self) -> bool {
        self.sample_count == 0
    }

    /// Minimum included positive/zero value, or infinity for an empty state.
    pub fn min_value(&self) -> f64 {
        self.min_value
    }

    /// Maximum included value, or negative infinity for an empty state.
    pub fn max_value(&self) -> f64 {
        self.max_value
    }

    /// Add one weighted sample.
    ///
    /// Invalid samples are recorded in [`Diagnostics`], counted, and returned
    /// as [`MeanError`] without updating the aggregate.  Zero values follow the
    /// configured [`ZeroPolicy`].
    pub fn add(&mut self, value: f64, weight: f64) -> Result<(), MeanError> {
        let index = self.observed;
        self.observed = self.observed.saturating_add(1);
        self.add_at_index(index, value, weight)
    }

    /// Add a value with unit weight.
    pub fn add_value(&mut self, value: f64) -> Result<(), MeanError> {
        self.add(value, 1.0)
    }

    /// Add a [`Sample`] or any tuple/`f64` convertible into one.
    pub fn add_sample<S>(&mut self, sample: S) -> Result<(), MeanError>
    where
        S: Into<Sample>,
    {
        let sample = sample.into();
        self.add(sample.value, sample.weight)
    }

    /// Alias for [`GeneralMean::add`], useful in builder-style pipelines.
    pub fn push(&mut self, value: f64, weight: f64) -> Result<(), MeanError> {
        self.add(value, weight)
    }

    /// Add all `(value, weight)` pairs, stopping at the first invalid sample.
    ///
    /// Every attempted invalid call is still recorded before this error is
    /// returned.  Use [`GeneralMean::extend`] to continue after errors.
    pub fn add_iter<I>(&mut self, samples: I) -> Result<u64, MeanError>
    where
        I: IntoIterator<Item = (f64, f64)>,
    {
        let mut accepted = 0;
        for (value, weight) in samples {
            self.add(value, weight)?;
            accepted = accepted.saturating_add(1);
        }
        Ok(accepted)
    }

    /// Create an accumulator from weighted `(value, weight)` pairs.
    pub fn from_weighted<I>(samples: I) -> Result<Self, MeanError>
    where
        I: IntoIterator<Item = (f64, f64)>,
    {
        let mut accumulator = Self::new();
        accumulator.add_iter(samples)?;
        Ok(accumulator)
    }

    /// Create an unweighted accumulator from values.
    pub fn from_values<I>(values: I) -> Result<Self, MeanError>
    where
        I: IntoIterator<Item = f64>,
    {
        let mut accumulator = Self::new();
        for value in values {
            accumulator.add_value(value)?;
        }
        Ok(accumulator)
    }

    /// Merge another shard summary into this accumulator.
    ///
    /// The operation is the same sufficient-statistic combination used by any
    /// binary tree.  Calls may be made in any tree/order; scaled summation
    /// keeps order-dependent rounding far below output precision.
    pub fn merge(&mut self, other: &GeneralMean) {
        self.weights.merge_positive(&other.weights);
        self.weighted_values.merge_positive(&other.weighted_values);
        self.weighted_reciprocals.merge_positive(&other.weighted_reciprocals);
        self.zero_weights.merge_positive(&other.zero_weights);
        self.weighted_logs.merge_signed(&other.weighted_logs);

        self.observed = self.observed.saturating_add(other.observed);
        self.sample_count = self.sample_count.saturating_add(other.sample_count);
        self.positive_count = self.positive_count.saturating_add(other.positive_count);
        self.zero_count = self.zero_count.saturating_add(other.zero_count);
        self.zero_weight_count =
            self.zero_weight_count.saturating_add(other.zero_weight_count);
        self.rejected_count = self.rejected_count.saturating_add(other.rejected_count);

        self.min_value = self.min_value.min(other.min_value);
        self.max_value = self.max_value.max(other.max_value);
        self.diagnostics.merge(&other.diagnostics);
    }

    /// Return a new accumulator containing `self` merged with `other`.
    pub fn merged(&self, other: &GeneralMean) -> GeneralMean {
        let mut result = self.clone();
        result.merge(other);
        result
    }

    /// Merge an iterator of owned shards with a left-fold binary tree.
    pub fn merge_all<I>(shards: I) -> GeneralMean
    where
        I: IntoIterator<Item = GeneralMean>,
    {
        let mut result = GeneralMean::new();
        for shard in shards {
            result.merge(&shard);
        }
        result
    }

    /// Compute all three means and the ordering projection report.
    pub fn means_with_report(&self) -> Result<(Means, OrderingReport), MeanError> {
        if self.weights.is_zero() {
            return Err(MeanError::Empty);
        }

        let arithmetic = ScaledSum::ratio(&self.weighted_values, &self.weights);
        let log_mean = ScaledSum::ratio(&self.weighted_logs, &self.weights);
        let geometric_raw = log_mean.exp();
        let harmonic_raw = if self.weighted_reciprocals.is_zero() {
            0.0
        } else {
            ScaledSum::ratio(&self.weights, &self.weighted_reciprocals)
        };

        let (geometric_raw, harmonic_raw) = if self.zero_weights.is_zero() {
            (geometric_raw, harmonic_raw)
        } else {
            (0.0, 0.0)
        };

        if !arithmetic.is_finite()
            || !geometric_raw.is_finite()
            || !harmonic_raw.is_finite()
        {
            return Err(MeanError::NonFiniteResult {
                arithmetic,
                geometric: geometric_raw,
                harmonic: harmonic_raw,
            });
        }

        let (means, report) = project_order(arithmetic, geometric_raw, harmonic_raw);
        Ok((means, report))
    }

    /// Compute ordered `H ≤ G ≤ A` means.
    pub fn means(&self) -> Result<Means, MeanError> {
        self.means_with_report().map(|(means, _)| means)
    }

    /// Weighted arithmetic mean.
    pub fn arithmetic_mean(&self) -> Result<f64, MeanError> {
        Ok(self.means()?.arithmetic)
    }

    /// Weighted geometric mean.
    pub fn geometric_mean(&self) -> Result<f64, MeanError> {
        Ok(self.means()?.geometric)
    }

    /// Weighted harmonic mean.
    pub fn harmonic_mean(&self) -> Result<f64, MeanError> {
        Ok(self.means()?.harmonic)
    }

    /// Return the ordering correction report for the current state.
    pub fn ordering_report(&self) -> Result<OrderingReport, MeanError> {
        self.means_with_report().map(|(_, report)| report)
    }

    /// Snapshot the ordered means; alias for [`GeneralMean::means`].
    pub fn result(&self) -> Result<Means, MeanError> {
        self.means()
    }

    fn add_at_index(
        &mut self,
        index: u64,
        value: f64,
        weight: f64,
    ) -> Result<(), MeanError> {
        if !value.is_finite() {
            return self.reject_invalid(index, value, weight, InvalidSampleKind::ValueNotFinite);
        }
        if !weight.is_finite() {
            return self.reject_invalid(index, value, weight, InvalidSampleKind::WeightNotFinite);
        }
        if value < 0.0 {
            return self.reject_invalid(index, value, weight, InvalidSampleKind::ValueNotPositive);
        }
        if weight < 0.0 {
            return self.reject_invalid(index, value, weight, InvalidSampleKind::WeightNotPositive);
        }

        if weight == 0.0 {
            self.diagnostics
                .record(Diagnostic::zero_weight(index, value, weight));
            self.zero_weight_count = self.zero_weight_count.saturating_add(1);
            return Ok(());
        }

        if value == 0.0 {
            self.zero_count = self.zero_count.saturating_add(1);
            self.diagnostics
                .record(Diagnostic::zero_value(index, value, weight));

            match self.policy {
                ZeroPolicy::Propagate => {
                    let (weight_mantissa, weight_exponent) = decompose_f64(weight);
                    self.weights
                        .add_positive_normalized(weight_mantissa, weight_exponent);
                    self.zero_weights
                        .add_positive_normalized(weight_mantissa, weight_exponent);
                    self.sample_count = self.sample_count.saturating_add(1);
                    self.min_value = 0.0;
                    self.max_value = self.max_value.max(0.0);
                    Ok(())
                }
                ZeroPolicy::Ignore => Ok(()),
                ZeroPolicy::Reject => {
                    self.rejected_count = self.rejected_count.saturating_add(1);
                    Err(MeanError::ZeroValueRejected { index, value, weight })
                }
            }
        } else {
            self.insert_positive(value, weight)
        }
    }

    fn reject_invalid(
        &mut self,
        index: u64,
        value: f64,
        weight: f64,
        kind: InvalidSampleKind,
    ) -> Result<(), MeanError> {
        self.diagnostics
            .record(Diagnostic::invalid(index, kind, value, weight));
        self.rejected_count = self.rejected_count.saturating_add(1);
        Err(MeanError::InvalidSample { index, value, weight, kind })
    }

    fn insert_positive(&mut self, value: f64, weight: f64) -> Result<(), MeanError> {
        let (weight_mantissa, weight_exponent) = decompose_f64(weight);
        let (value_mantissa, value_exponent) = decompose_f64(value);

        self.weights
            .add_positive_normalized(weight_mantissa, weight_exponent);
        self.weighted_values.add_raw_positive(
            weight_mantissa * value_mantissa,
            weight_exponent.saturating_add(value_exponent),
        );
        self.weighted_reciprocals.add_raw_positive(
            weight_mantissa / value_mantissa,
            weight_exponent.saturating_sub(value_exponent),
        );

        let log_value = value.ln();
        let (log_mantissa, log_exponent) = decompose_f64(log_value);
        self.weighted_logs.add_raw_signed(
            weight_mantissa * log_mantissa,
            weight_exponent.saturating_add(log_exponent),
        );

        self.sample_count = self.sample_count.saturating_add(1);
        self.positive_count = self.positive_count.saturating_add(1);
        self.min_value = self.min_value.min(value);
        self.max_value = self.max_value.max(value);
        Ok(())
    }
}

impl Extend<Sample> for GeneralMean {
    fn extend<I>(&mut self, iter: I)
    where
        I: IntoIterator<Item = Sample>,
    {
        for sample in iter {
            let _ = self.add_sample(sample);
        }
    }
}

impl<'a> core::ops::AddAssign<&'a GeneralMean> for GeneralMean {
    fn add_assign(&mut self, rhs: &'a GeneralMean) {
        self.merge(rhs);
    }
}

impl<'a> core::ops::Add<&'a GeneralMean> for GeneralMean {
    type Output = GeneralMean;

    fn add(mut self, rhs: &'a GeneralMean) -> GeneralMean {
        self.merge(rhs);
        self
    }
}

/// Project tiny floating-point ordering inversions onto the required total
/// order `H <= G <= A`.  The corrections are only equality projections; the
/// underlying scaled moments retain the full numerical result.
fn project_order(arithmetic: f64, geometric: f64, harmonic: f64) -> (Means, OrderingReport) {
    let raw_order_ok = harmonic <= geometric && geometric <= arithmetic;
    let mut corrections = 0u8;
    let mut max_absolute_violation = 0.0_f64;

    let mut arithmetic = arithmetic;
    let mut geometric = geometric;
    let mut harmonic = harmonic;

    if geometric > arithmetic {
        max_absolute_violation = max_absolute_violation.max(geometric - arithmetic);
        geometric = arithmetic;
        corrections = corrections.saturating_add(1);
    }

    if harmonic > geometric {
        max_absolute_violation = max_absolute_violation.max(harmonic - geometric);
        harmonic = geometric;
        corrections = corrections.saturating_add(1);
    }

    if harmonic > arithmetic {
        max_absolute_violation = max_absolute_violation.max(harmonic - arithmetic);
        harmonic = arithmetic;
        corrections = corrections.saturating_add(1);
    }

    (
        Means { arithmetic, geometric, harmonic },
        OrderingReport {
            raw_order_ok,
            corrections,
            max_absolute_violation,
        },
    )
}

/// Convenience weighted mean aggregation from `(value, weight)` pairs.
pub fn weighted_means<I>(samples: I) -> Result<Means, MeanError>
where
    I: IntoIterator<Item = (f64, f64)>,
{
    GeneralMean::from_weighted(samples)?.means()
}

/// Unweighted arithmetic mean convenience function.
pub fn arithmetic_mean<I>(values: I) -> Result<f64, MeanError>
where
    I: IntoIterator<Item = f64>,
{
    GeneralMean::from_values(values)?.arithmetic_mean()
}

/// Unweighted geometric mean convenience function.
pub fn geometric_mean<I>(values: I) -> Result<f64, MeanError>
where
    I: IntoIterator<Item = f64>,
{
    GeneralMean::from_values(values)?.geometric_mean()
}

/// Unweighted harmonic mean convenience function.
pub fn harmonic_mean<I>(values: I) -> Result<f64, MeanError>
where
    I: IntoIterator<Item = f64>,
{
    GeneralMean::from_values(values)?.harmonic_mean()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn approx_equal(actual: f64, expected: f64, tolerance: f64) -> bool {
        let scale = expected.abs().max(1.0);
        (actual - expected).abs() <= tolerance * scale
    }

    #[test]
    fn known_unweighted_means() {
        let means = GeneralMean::from_values([2.0, 4.0]).unwrap().means().unwrap();
        assert!(approx_equal(means.arithmetic, 3.0, 1e-15));
        assert!(approx_equal(means.geometric, (8.0_f64).sqrt(), 1e-15));
        assert!(approx_equal(means.harmonic, 8.0 / 3.0, 1e-15));
        assert!(means.harmonic <= means.geometric);
        assert!(means.geometric <= means.arithmetic);
    }

    #[test]
    fn known_weighted_means() {
        let means = GeneralMean::from_weighted([(2.0, 1.0), (4.0, 3.0)])
            .unwrap()
            .means()
            .unwrap();
        assert!(approx_equal(means.arithmetic, 3.5, 1e-15));
        assert!(approx_equal(means.geometric, 128.0_f64.powf(0.25), 1e-14));
        assert!(approx_equal(means.harmonic, 3.2, 1e-15));
        assert!(means.harmonic <= means.geometric);
        assert!(means.geometric <= means.arithmetic);
    }

    #[test]
    fn extreme_span_does_not_overflow_or_underflow() {
        let means = GeneralMean::from_weighted([(1e-150, 1.0), (1e150, 1.0)])
            .unwrap()
            .means()
            .unwrap();
        assert!(means.arithmetic.is_finite());
        assert!(means.geometric.is_finite());
        assert!(means.harmonic.is_finite());
        assert!(approx_equal(means.geometric, 1.0, 1e-12));
        assert!(approx_equal(means.harmonic, 2e-150, 1e-12));
        assert!(means.harmonic <= means.geometric);
        assert!(means.geometric <= means.arithmetic);
    }

    #[test]
    fn zero_value_propagates_and_diagnoses() {
        let mut aggregate = GeneralMean::new();
        aggregate.add(0.0, 2.0).unwrap();
        aggregate.add(4.0, 1.0).unwrap();
        let means = aggregate.means().unwrap();
        assert_eq!(means.arithmetic, 4.0 / 3.0);
        assert_eq!(means.geometric, 0.0);
        assert_eq!(means.harmonic, 0.0);
        assert_eq!(aggregate.diagnostics().count(DiagnosticKind::ZeroValue), 1);
    }

    #[test]
    fn strict_zero_policy_rejects_without_state() {
        let mut aggregate = GeneralMean::with_policy(ZeroPolicy::Reject);
        let error = aggregate.add(0.0, 1.0).unwrap_err();
        assert!(matches!(error, MeanError::ZeroValueRejected { .. }));
        assert!(aggregate.is_empty());
        assert_eq!(aggregate.rejected_count(), 1);
        assert_eq!(aggregate.diagnostics().count(DiagnosticKind::ZeroValue), 1);
    }

    #[test]
    fn zero_weight_is_ignored_and_empty_is_reported() {
        let mut aggregate = GeneralMean::new();
        aggregate.add(1e150, 0.0).unwrap();
        assert!(aggregate.means().is_err());
        assert_eq!(aggregate.zero_weight_count(), 1);
        assert_eq!(
            aggregate.diagnostics().count(DiagnosticKind::ZeroWeight),
            1
        );
    }

    #[test]
    fn invalid_samples_are_structured_errors_and_do_not_panic() {
        let mut aggregate = GeneralMean::new();
        assert!(matches!(
            aggregate.add(f64::NAN, 1.0),
            Err(MeanError::InvalidSample { kind: InvalidSampleKind::ValueNotFinite, .. })
        ));
        assert!(matches!(
            aggregate.add(1.0, f64::INFINITY),
            Err(MeanError::InvalidSample { kind: InvalidSampleKind::WeightNotFinite, .. })
        ));
        assert!(matches!(
            aggregate.add(-1.0, 1.0),
            Err(MeanError::InvalidSample { kind: InvalidSampleKind::ValueNotPositive, .. })
        ));
        assert!(matches!(
            aggregate.add(1.0, -1.0),
            Err(MeanError::InvalidSample { kind: InvalidSampleKind::WeightNotPositive, .. })
        ));
        assert_eq!(aggregate.rejected_count(), 4);
        assert_eq!(aggregate.diagnostics().total_events(), 4);
        assert!(aggregate.means().is_err());
    }

    #[test]
    fn weight_power_of_two_scaling_is_bitwise_invariant() {
        let values = [1e-140, 2.5, 17.0, 1e140, 0.25];
        let weights = [1e-80, 3.0, 0.5, 1e80, 2.0];
        let original = GeneralMean::from_weighted(values.iter().zip(weights).map(|(&v, &w)| (v, w)))
            .unwrap()
            .means()
            .unwrap();
        let scaled = GeneralMean::from_weighted(
            values.iter().zip(weights).map(|(&v, &w)| (v, w * 2.0)),
        )
        .unwrap()
        .means()
        .unwrap();
        assert_eq!(original.arithmetic.to_bits(), scaled.arithmetic.to_bits());
        assert_eq!(original.geometric.to_bits(), scaled.geometric.to_bits());
        assert_eq!(original.harmonic.to_bits(), scaled.harmonic.to_bits());
    }

    #[test]
    fn arbitrary_merge_orders_are_stable() {
        let samples: Vec<(f64, f64)> = deterministic_samples(512);
        let direct = GeneralMean::from_weighted(samples.iter().copied()).unwrap().means().unwrap();

        let parts: Vec<Vec<(f64, f64)>> = (0..8)
            .map(|part| {
                let start = part * samples.len() / 8;
                let end = (part + 1) * samples.len() / 8;
                samples[start..end].to_vec()
            })
            .collect();
        let shards: Vec<GeneralMean> = parts
            .iter()
            .map(|part| GeneralMean::from_weighted(part.iter().copied()).unwrap())
            .collect();

        let mut left = GeneralMean::new();
        for shard in &shards {
            left.merge(shard);
        }
        let left = left.means().unwrap();

        let mut reversed = GeneralMean::new();
        for shard in shards.iter().rev() {
            reversed.merge(shard);
        }
        let reversed = reversed.means().unwrap();

        let balanced = merge_balanced(&shards).means().unwrap();

        for merged in [left, reversed, balanced] {
            assert!(relative_close(merged.arithmetic, direct.arithmetic, 1e-12));
            assert!(relative_close(merged.geometric, direct.geometric, 1e-12));
            assert!(relative_close(merged.harmonic, direct.harmonic, 1e-12));
            assert!(merged.harmonic <= merged.geometric);
            assert!(merged.geometric <= merged.arithmetic);
        }
    }

    fn deterministic_samples(count: usize) -> Vec<(f64, f64)> {
        let mut state = 0x1234_5678_u64;
        let mut next = || {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            state
        };
        (0..count)
            .map(|_| {
                let value_exponent = -150.0 + 300.0 * (next() as f64 / u64::MAX as f64);
                let weight_exponent = -100.0 + 200.0 * (next() as f64 / u64::MAX as f64);
                (10f64.powf(value_exponent), 10f64.powf(weight_exponent))
            })
            .collect()
    }

    fn merge_balanced(shards: &[GeneralMean]) -> GeneralMean {
        assert!(!shards.is_empty());
        if shards.len() == 1 {
            return shards[0].clone();
        }
        let middle = shards.len() / 2;
        let left = merge_balanced(&shards[..middle]);
        let right = merge_balanced(&shards[middle..]);
        left.merged(&right)
    }

    fn relative_close(actual: f64, expected: f64, tolerance: f64) -> bool {
        if expected == 0.0 {
            return actual == 0.0;
        }
        (actual - expected).abs() <= tolerance * expected.abs()
    }
}
