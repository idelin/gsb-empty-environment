use core::fmt;

/// Reason why a raw sample cannot participate in the aggregate.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[non_exhaustive]
pub enum InvalidSampleKind {
    /// The value is NaN, positive infinity, or negative infinity.
    ValueNotFinite,
    /// The value is strictly negative; ratios are expected to be non-negative.
    ValueNotPositive,
    /// The weight is NaN or infinite.
    WeightNotFinite,
    /// The weight is strictly negative.
    WeightNotPositive,
}

impl InvalidSampleKind {
    /// Stable machine-readable code.
    pub fn code(self) -> &'static str {
        match self {
            Self::ValueNotFinite => "value_not_finite",
            Self::ValueNotPositive => "value_not_positive",
            Self::WeightNotFinite => "weight_not_finite",
            Self::WeightNotPositive => "weight_not_positive",
        }
    }

    /// Human-readable explanation.
    pub fn message(self) -> &'static str {
        match self {
            Self::ValueNotFinite => "sample value must be finite",
            Self::ValueNotPositive => "sample value must be non-negative",
            Self::WeightNotFinite => "sample weight must be finite",
            Self::WeightNotPositive => "sample weight must be non-negative",
        }
    }
}

/// Structured failure returned by strict streaming and query APIs.
#[derive(Debug, Clone, Copy, PartialEq)]
#[non_exhaustive]
pub enum MeanError {
    /// No effective positive-weight sample is available.
    Empty,
    /// A sample violated the input contract.
    InvalidSample {
        /// Zero-based index observed by this accumulator.
        index: u64,
        /// The offending value.
        value: f64,
        /// The offending weight.
        weight: f64,
        /// The specific validation failure.
        kind: InvalidSampleKind,
    },
    /// A zero value was supplied while [`crate::ZeroPolicy::Reject`] was active.
    ZeroValueRejected {
        /// Zero-based index observed by this accumulator.
        index: u64,
        /// The zero value.
        value: f64,
        /// Its positive weight.
        weight: f64,
    },
    /// A numerical result was not finite despite robust scaling.
    NonFiniteResult {
        /// Raw arithmetic estimate.
        arithmetic: f64,
        /// Raw geometric estimate.
        geometric: f64,
        /// Raw harmonic estimate.
        harmonic: f64,
    },
}

impl fmt::Display for MeanError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Empty => write!(f, "generalized mean aggregate is empty"),
            Self::InvalidSample { index, value, weight, kind } => write!(
                f,
                "invalid sample at index {index}: {} (value={value}, weight={weight}, code={})",
                kind.message(),
                kind.code()
            ),
            Self::ZeroValueRejected { index, value, weight } => write!(
                f,
                "zero value at index {index} rejected by policy (value={value}, weight={weight})"
            ),
            Self::NonFiniteResult { arithmetic, geometric, harmonic } => write!(
                f,
                "non-finite mean result: arithmetic={arithmetic}, geometric={geometric}, harmonic={harmonic}"
            ),
        }
    }
}

impl std::error::Error for MeanError {}
