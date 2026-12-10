use std::error::Error;
use std::fmt;
use std::hash::Hash;

use crate::config::Config;
use crate::hash::FxHashMap;
use crate::intern::PatternInterner;
use crate::ring::HistoryRing;

/// Error returned when two shards have incompatible history shapes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum MergeError {
    /// The two accumulators use different Y/X history lengths.
    ShapeMismatch {
        /// Y history length in the left shard.
        left_y: usize,
        /// X history length in the left shard.
        left_x: usize,
        /// Y history length in the right shard.
        right_y: usize,
        /// X history length in the right shard.
        right_x: usize,
    },
    /// No shards were supplied to [`merge_shards`].
    EmptyShards,
}

impl fmt::Display for MergeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::ShapeMismatch {
                left_y,
                left_x,
                right_y,
                right_x,
            } => write!(
                f,
                "cannot merge TE shards with shapes ({left_y}, {left_x}) and ({right_y}, {right_x})"
            ),
            Self::EmptyShards => write!(f, "cannot merge an empty sequence of shards"),
        }
    }
}

impl Error for MergeError {}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
struct YTargetKey<T> {
    y_context: u32,
    target: T,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
struct ContextKey {
    y_context: u32,
    x_context: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
struct JointKey<T> {
    y_context: u32,
    x_context: u32,
    target: T,
}

/// A compensated summation accumulator for tiny cancellation-sensitive TE sums.
#[derive(Clone, Copy, Debug, Default)]
struct KahanSum {
    sum: f64,
    correction: f64,
}

impl KahanSum {
    #[inline]
    fn add(&mut self, value: f64) {
        let adjusted = value - self.correction;
        let next = self.sum + adjusted;
        self.correction = (next - self.sum) - adjusted;
        self.sum = next;
    }

    #[must_use]
    const fn value(self) -> f64 {
        self.sum
    }
}

/// Snapshot of all transfer-entropy estimates and sufficient-count statistics.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct TeReport {
    /// Nonnegative TE in the unit selected by [`Config`].
    pub te: f64,
    /// Nonnegative natural-log TE (nats).
    pub te_nats: f64,
    /// Nonnegative base-two TE (bits).
    pub te_bits: f64,
    /// Raw plug-in TE in nats before the final nonnegative clamp.
    ///
    /// It is mathematically nonnegative; this field exposes the unclamped
    /// floating-point accumulation for diagnostics and bias work.
    pub plugin_nats: f64,
    /// First-order Miller–Madow finite-sample bias estimate in nats.
    pub miller_madow_bias_nats: f64,
    /// Bias-corrected TE in nats, clamped to zero.
    pub bias_corrected_nats: f64,
    /// Bias-corrected TE in the configured logarithmic unit, clamped to zero.
    pub bias_corrected_te: f64,
    /// Number of counted transitions (one per positive-weight transition).
    pub transitions: u64,
    /// Sum of transition weights.
    pub weighted_total: u64,
    /// Number of occupied `(Y history, X history, next Y)` cells.
    pub joint_cells: usize,
    /// Number of occupied `(Y history, next Y)` cells.
    pub y_target_cells: usize,
    /// Number of occupied `(Y history, X history)` contexts.
    pub context_cells: usize,
    /// Number of occupied Y-history contexts.
    pub y_contexts: usize,
    /// Number of distinct X-history patterns.
    pub x_patterns: usize,
}

impl TeReport {
    fn empty() -> Self {
        Self {
            te: 0.0,
            te_nats: 0.0,
            te_bits: 0.0,
            plugin_nats: 0.0,
            miller_madow_bias_nats: 0.0,
            bias_corrected_nats: 0.0,
            bias_corrected_te: 0.0,
            transitions: 0,
            weighted_total: 0,
            joint_cells: 0,
            y_target_cells: 0,
            context_cells: 0,
            y_contexts: 0,
            x_patterns: 0,
        }
    }
}

/// Streaming transfer-entropy estimator from source series `X` to destination
/// series `Y`.
///
/// A paired observation `(x_t, y_t)` is pushed in chronological order. When a
/// new `(x_n, y_n)` arrives, the transition predicts `y_n` from the previous
/// `y_history` values of Y and the previous `x_history` values of X:
///
/// `TE(X -> Y) = I(Y_n ; X_{n-1}, ..., X_{n-l} | Y_{n-1}, ..., Y_{n-k})`.
///
/// Counts are exact for `T: Copy + Eq + Hash`; no crate or runtime dependency
/// is used. The reported plug-in value is the empirical conditional mutual
/// information and is clamped only to remove floating-point sign noise.
#[derive(Debug)]
pub struct TransferEntropy<T>
where
    T: Copy + Eq + Hash,
{
    config: Config,
    y_intern: PatternInterner<T>,
    x_intern: PatternInterner<T>,
    y_counts: FxHashMap<u32, u64>,
    y_target_counts: FxHashMap<YTargetKey<T>, u64>,
    context_counts: FxHashMap<ContextKey, u64>,
    joint_counts: FxHashMap<JointKey<T>, u64>,
    y_ring: HistoryRing<T>,
    x_ring: HistoryRing<T>,
    head_y: Vec<T>,
    head_x: Vec<T>,
    head_weights: Vec<u64>,
    y_scratch: Vec<T>,
    x_scratch: Vec<T>,
    samples: u64,
    transition_count: u64,
    weighted_total: u64,
}

impl<T> TransferEntropy<T>
where
    T: Copy + Eq + Hash,
{
    /// Creates a natural-log estimator with one value of history on each side.
    pub fn new(y_history: usize, x_history: usize) -> Result<Self, crate::config::ConfigError> {
        Ok(Self::with_config(Config::nats(y_history, x_history)?))
    }

    /// Creates an estimator from a validated configuration.
    #[must_use]
    pub fn with_config(config: Config) -> Self {
        let window = config.y_history().max(config.x_history());
        Self {
            config,
            y_intern: PatternInterner::new(),
            x_intern: PatternInterner::new(),
            y_counts: FxHashMap::default(),
            y_target_counts: FxHashMap::default(),
            context_counts: FxHashMap::default(),
            joint_counts: FxHashMap::default(),
            y_ring: HistoryRing::new(window),
            x_ring: HistoryRing::new(window),
            head_y: Vec::with_capacity(window),
            head_x: Vec::with_capacity(window),
            head_weights: Vec::with_capacity(window),
            y_scratch: Vec::with_capacity(config.y_history()),
            x_scratch: Vec::with_capacity(config.x_history()),
            samples: 0,
            transition_count: 0,
            weighted_total: 0,
        }
    }

    /// Returns the active history and logarithm configuration.
    #[must_use]
    pub const fn config(&self) -> Config {
        self.config
    }

    /// Number of paired observations pushed into this accumulator.
    #[must_use]
    pub const fn sample_count(&self) -> u64 {
        self.samples
    }

    /// Number of transitions that had enough history to be counted.
    #[must_use]
    pub const fn transition_count(&self) -> u64 {
        self.transition_count
    }

    /// Sum of weights over counted transitions.
    #[must_use]
    pub const fn weighted_total(&self) -> u64 {
        self.weighted_total
    }

    /// Clears all statistics while retaining the configuration.
    pub fn reset(&mut self) {
        *self = Self::with_config(self.config);
    }

    /// Pushes one unweighted chronological pair `(X_t, Y_t)`.
    #[inline]
    pub fn push(&mut self, x: T, y: T) {
        self.push_weighted(x, y, 1);
    }

    /// Alias for [`TransferEntropy::push`], convenient for streaming services.
    #[inline]
    pub fn update(&mut self, x: T, y: T) {
        self.push(x, y);
    }

    /// Alias for [`TransferEntropy::push`].
    #[inline]
    pub fn add_pair(&mut self, x: T, y: T) {
        self.push(x, y);
    }

    /// Pushes one chronological pair with an integer replication/importance
    /// weight.
    ///
    /// Multiplying every positive weight by the same positive integer leaves the
    /// normalized empirical TE unchanged. Zero-weight observations still feed
    /// the history windows for later transitions.
    #[inline]
    pub fn push_weighted(&mut self, x: T, y: T, weight: u64) {
        let window = self.config.y_history().max(self.config.x_history());
        if self.head_y.len() < window {
            self.head_y.push(y);
            self.head_x.push(x);
            self.head_weights.push(weight);
        }

        let prior_samples = self.samples;
        self.samples = self.samples.saturating_add(1);

        if prior_samples >= window {
            self.y_ring.fill_last(self.config.y_history(), &mut self.y_scratch);
            self.x_ring.fill_last(self.config.x_history(), &mut self.x_scratch);
            self.record_transition(
                &self.y_scratch,
                &self.x_scratch,
                y,
                weight,
            );
        }

        self.y_ring.push(y);
        self.x_ring.push(x);
    }

    /// Pushes a chronological slice of paired observations.
    pub fn push_slice(&mut self, pairs: &[(T, T)]) {
        for &(x, y) in pairs {
            self.push(x, y);
        }
    }

    /// Builds and consumes an entire paired slice.
    #[must_use]
    pub fn from_slice(config: Config, pairs: &[(T, T)]) -> Self {
        let mut estimator = Self::with_config(config);
        estimator.push_slice(pairs);
        estimator
    }

    #[inline]
    fn record_transition(
        &mut self,
        y_context: &[T],
        x_context: &[T],
        target_y: T,
        weight: u64,
    ) {
        if weight == 0 {
            return;
        }

        let y_id = self.y_intern.intern(y_context);
        let x_id = self.x_intern.intern(x_context);

        add_count(&mut self.y_counts, y_id, weight);
        add_count(
            &mut self.y_target_counts,
            YTargetKey {
                y_context: y_id,
                target: target_y,
            },
            weight,
        );
        add_count(
            &mut self.context_counts,
            ContextKey {
                y_context: y_id,
                x_context: x_id,
            },
            weight,
        );
        add_count(
            &mut self.joint_counts,
            JointKey {
                y_context: y_id,
                x_context: x_id,
                target: target_y,
            },
            weight,
        );

        self.weighted_total = self.weighted_total.saturating_add(weight);
        self.transition_count = self.transition_count.saturating_add(1);
    }

    /// Computes the full report from the current sufficient counts.
    #[must_use]
    pub fn report(&self) -> TeReport {
        if self.joint_counts.is_empty() || self.weighted_total == 0 {
            return TeReport::empty();
        }

        let total_weight = self.weighted_total as f64;
        let mut sum = KahanSum::default();

        for (key, joint_weight) in &self.joint_counts {
            let context_weight = self.context_counts[&ContextKey {
                y_context: key.y_context,
                x_context: key.x_context,
            }];
            let y_target_weight = self.y_target_counts[&YTargetKey {
                y_context: key.y_context,
                target: key.target,
            }];
            let y_context_weight = self.y_counts[&key.y_context];

            let joint_probability = *joint_weight as f64 / context_weight as f64;
            let y_target_probability =
                y_target_weight as f64 / y_context_weight as f64;

            let contribution = (*joint_weight as f64 / total_weight)
                * (joint_probability.ln() - y_target_probability.ln());
            sum.add(contribution);
        }

        let plugin_nats = sum.value();
        let bias_nats = self.miller_madow_bias_nats();
        let te_nats = plugin_nats.max(0.0);
        let corrected_nats = (plugin_nats - bias_nats).max(0.0);
        let scale = self.config.log_scale();

        TeReport {
            te: te_nats * scale,
            te_nats,
            te_bits: te_nats / std::f64::consts::LN_2,
            plugin_nats,
            miller_madow_bias_nats: bias_nats,
            bias_corrected_nats: corrected_nats,
            bias_corrected_te: corrected_nats * scale,
            transitions: self.transition_count,
            weighted_total: self.weighted_total,
            joint_cells: self.joint_counts.len(),
            y_target_cells: self.y_target_counts.len(),
            context_cells: self.context_counts.len(),
            y_contexts: self.y_counts.len(),
            x_patterns: self.x_intern.len(),
        }
    }

    /// Returns the nonnegative empirical TE in the configured logarithm unit.
    #[must_use]
    pub fn te(&self) -> f64 {
        self.report().te
    }

    /// Returns the nonnegative empirical TE in nats.
    #[must_use]
    pub fn te_nats(&self) -> f64 {
        self.report().te_nats
    }

    /// Returns the nonnegative empirical TE in bits.
    #[must_use]
    pub fn te_bits(&self) -> f64 {
        self.report().te_bits
    }

    /// Miller–Madow first-order correction for the plug-in conditional entropy
    /// difference, expressed in nats.
    ///
    /// The correction is the occupied-bin parameter difference divided by
    /// `2 * transition_count`. It is useful as a finite-sample null-bias
    /// diagnostic; the primary [`TransferEntropy::te`] remains the exact
    /// empirical CMI.
    #[must_use]
    pub fn miller_madow_bias_nats(&self) -> f64 {
        let joint_parameters = self.joint_counts.len() as i64 - self.context_counts.len() as i64;
        let y_parameters =
            self.y_target_counts.len() as i64 - self.y_counts.len() as i64;
        let parameter_difference = joint_parameters - y_parameters;

        if parameter_difference <= 0 || self.transition_count == 0 {
            return 0.0;
        }

        parameter_difference as f64 / (2.0 * self.transition_count as f64)
    }

    /// Returns Miller–Madow bias-corrected TE, clamped to the guaranteed
    /// nonnegative range.
    #[must_use]
    pub fn te_bias_corrected(&self) -> f64 {
        self.report().bias_corrected_te
    }

    /// Merges `other`, which must be the immediately following time-continuous
    /// shard, into this accumulator.
    ///
    /// Independent shards normally omit transitions whose targets lie in the
    /// first `max(y_history, x_history)` samples of the right shard because
    /// those contexts cross the split. This method reconstructs those boundary
    /// transitions from the left shard's retained tail and the right shard's
    /// retained head before adding the disjoint internal count tables.
    pub fn merge_contiguous(&mut self, other: &Self) -> Result<(), MergeError> {
        if !self.config.same_shape(&other.config) {
            return Err(MergeError::ShapeMismatch {
                left_y: self.config.y_history(),
                left_x: self.config.x_history(),
                right_y: other.config.y_history(),
                right_x: other.config.x_history(),
            });
        }

        self.repair_boundary_from(other);
        self.merge_counts_from(other);

        self.samples = self.samples.saturating_add(other.samples);
        self.transition_count = self.transition_count.saturating_add(other.transition_count);
        self.weighted_total = self.weighted_total.saturating_add(other.weighted_total);

        self.y_ring = other.y_ring.clone();
        self.x_ring = other.x_ring.clone();
        if self.head_y.is_empty() {
            self.head_y = other.head_y.clone();
            self.head_x = other.head_x.clone();
            self.head_weights = other.head_weights.clone();
        }

        Ok(())
    }

    /// Convenience alias for [`Self::merge_contiguous`].
    pub fn merge(&mut self, other: &Self) -> Result<(), MergeError> {
        self.merge_contiguous(other)
    }

    /// Consumes `other` and returns the merged continuous accumulator.
    pub fn merge_adjacent(mut self, other: Self) -> Result<Self, MergeError> {
        self.merge_contiguous(&other)?;
        Ok(self)
    }

    fn repair_boundary_from(&mut self, other: &Self) {
        if other.head_y.is_empty() {
            return;
        }

        let window = self.config.y_history().max(self.config.x_history());
        let mut previous_y = Vec::new();
        let mut previous_x = Vec::new();
        self.y_ring.fill_last(window, &mut previous_y);
        self.x_ring.fill_last(window, &mut previous_x);

        let mut combined_y = previous_y.clone();
        combined_y.extend_from_slice(&other.head_y);
        let mut combined_x = previous_x.clone();
        combined_x.extend_from_slice(&other.head_x);

        let previous_len = previous_y.len();
        let y_history = self.config.y_history();
        let x_history = self.config.x_history();

        for index in 0..other.head_y.len() {
            let y_start =
                previous_len as isize + index as isize - y_history as isize;
            let x_start =
                previous_len as isize + index as isize - x_history as isize;

            if y_start < 0 || x_start < 0 {
                continue;
            }

            let y_start = y_start as usize;
            let x_start = x_start as usize;
            let y_end = y_start + y_history;
            let x_end = x_start + x_history;

            if y_end > combined_y.len() || x_end > combined_x.len() {
                continue;
            }

            let target_y = other.head_y[index];
            let weight = other.head_weights[index];
            self.record_transition(
                &combined_y[y_start..y_end],
                &combined_x[x_start..x_end],
                target_y,
                weight,
            );
        }
    }

    fn merge_counts_from(&mut self, other: &Self) {
        for (y_id, count) in &other.y_counts {
            let pattern = other.y_intern.pattern(*y_id);
            let merged_id = self.y_intern.intern(pattern);
            add_count(&mut self.y_counts, merged_id, *count);
        }

        for (key, count) in &other.y_target_counts {
            let y_pattern = other.y_intern.pattern(key.y_context);
            let merged_y = self.y_intern.intern(y_pattern);
            add_count(
                &mut self.y_target_counts,
                YTargetKey {
                    y_context: merged_y,
                    target: key.target,
                },
                *count,
            );
        }

        for (key, count) in &other.context_counts {
            let y_pattern = other.y_intern.pattern(key.y_context);
            let x_pattern = other.x_intern.pattern(key.x_context);
            let merged_y = self.y_intern.intern(y_pattern);
            let merged_x = self.x_intern.intern(x_pattern);
            add_count(
                &mut self.context_counts,
                ContextKey {
                    y_context: merged_y,
                    x_context: merged_x,
                },
                *count,
            );
        }

        for (key, count) in &other.joint_counts {
            let y_pattern = other.y_intern.pattern(key.y_context);
            let x_pattern = other.x_intern.pattern(key.x_context);
            let merged_y = self.y_intern.intern(y_pattern);
            let merged_x = self.x_intern.intern(x_pattern);
            add_count(
                &mut self.joint_counts,
                JointKey {
                    y_context: merged_y,
                    x_context: merged_x,
                    target: key.target,
                },
                *count,
            );
        }
    }
}

impl<T> Default for TransferEntropy<T>
where
    T: Copy + Eq + Hash,
{
    fn default() -> Self {
        Self::with_config(Config::default())
    }
}

impl<T> Extend<(T, T)> for TransferEntropy<T>
where
    T: Copy + Eq + Hash,
{
    fn extend<I>(&mut self, iter: I)
    where
        I: IntoIterator<Item = (T, T)>,
    {
        for (x, y) in iter {
            self.push(x, y);
        }
    }
}

impl<T> FromIterator<(T, T)> for TransferEntropy<T>
where
    T: Copy + Eq + Hash,
{
    fn from_iter<I>(iter: I) -> Self
    where
        I: IntoIterator<Item = (T, T)>,
    {
        let mut estimator = Self::with_config(Config::default());
        estimator.extend(iter);
        estimator
    }
}

/// Merges independently processed, time-ordered contiguous shards.
///
/// The first shard is used as the accumulator. Every later shard is joined with
/// [`TransferEntropy::merge_contiguous`], restoring all cross-boundary lag
/// transitions.
pub fn merge_shards<T>(
    shards: Vec<TransferEntropy<T>>,
) -> Result<TransferEntropy<T>, MergeError>
where
    T: Copy + Eq + Hash,
{
    let mut shards = shards.into_iter();
    let first = shards.next().ok_or(MergeError::EmptyShards)?;
    let mut merged = first;
    for shard in shards {
        merged.merge_contiguous(&shard)?;
    }
    Ok(merged)
}

#[inline]
fn add_count<K>(map: &mut FxHashMap<K, u64>, key: K, delta: u64)
where
    K: Hash + Eq,
{
    use std::collections::hash_map::Entry;

    match map.entry(key) {
        Entry::Occupied(mut entry) => {
            let current = entry.get();
            *entry.get_mut() = current.saturating_add(delta);
        }
        Entry::Vacant(entry) => {
            entry.insert(delta);
        }
    }
}
