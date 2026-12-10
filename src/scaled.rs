//! Overflow-safe, mergeable scaled summation.
//!
//! A [`ScaledSum`] stores `mantissa * 2^exponent`, where `mantissa` is kept
//! in the binary normalized range `[0.5, 1)` (or its negative).  This keeps
//! products and quotients of ratios spanning hundreds of decimal orders away
//! from `f64` overflow and underflow until the final mean ratio is formed.

const SIGN_BIT: u64 = 0x8000_0000_0000_0000;
const EXPONENT_MASK: u64 = 0x7ff0_0000_0000_0000;
const MANTISSA_MASK: u64 = 0x000f_ffff_ffff_ffff;

/// Decompose a finite `f64` into a normalized signed coefficient and binary
/// exponent such that `value == mantissa * 2^exponent`.
#[inline]
pub(crate) fn decompose_f64(value: f64) -> (f64, i32) {
    let bits = value.to_bits();
    let sign_bit = bits & SIGN_BIT;
    let exponent_field = ((bits & EXPONENT_MASK) >> 52) as i32;
    let fraction = bits & MANTISSA_MASK;

    if exponent_field == 0 {
        if fraction == 0 {
            return (0.0, 0);
        }

        // The fraction is a subnormal integer with its highest set bit at
        // position at most 51.  Shift it left until the implicit leading one
        // is at bit 52, then encode it as a normal coefficient.
        let leading_zeros = fraction.leading_zeros() as i32;
        let shift = leading_zeros - 11;
        let normalized_fraction = fraction << shift;
        let mantissa_bits =
            sign_bit | (1022u64 << 52) | (normalized_fraction & MANTISSA_MASK);
        let mantissa = f64::from_bits(mantissa_bits);
        let exponent = -1010 - leading_zeros;
        return (mantissa, exponent);
    }

    if exponent_field == 2047 {
        debug_assert!(value.is_finite(), "ScaledSum only accepts finite values");
        return (value, 0);
    }

    // Re-encode the same significand with IEEE unbiased exponent -1, which is
    // the canonical coefficient range [0.5, 1).
    let mantissa_bits = sign_bit | (1022u64 << 52) | fraction;
    let mantissa = f64::from_bits(mantissa_bits);
    let exponent = exponent_field - 1022;
    (mantissa, exponent)
}

/// Construct the exact or correctly rounded power of two needed by fallback
/// scaling outside the directly representable normal exponent field.
#[inline]
fn power_of_two(exponent: i32) -> f64 {
    if exponent >= 1024 {
        return f64::INFINITY;
    }
    if exponent >= -1022 {
        return f64::from_bits(((exponent + 1023) as u64) << 52);
    }
    if exponent >= -1074 {
        let shift = (exponent + 1074) as u32;
        return f64::from_bits(1u64 << shift);
    }
    0.0
}

/// Multiply a canonical normalized coefficient (`mantissa` with the bit
/// exponent field 1022) by `2^target`.
#[inline]
fn scale_canonical(mantissa: f64, target: i32) -> f64 {
    let bits = mantissa.to_bits();
    let sign_bit = bits & SIGN_BIT;
    let fraction = bits & MANTISSA_MASK;
    let exponent_field = target as i64 + 1022;

    if (1..=2046).contains(&exponent_field) {
        return f64::from_bits(
            sign_bit | ((exponent_field as u64) << 52) | fraction,
        );
    }
    if exponent_field > 2046 {
        return if sign_bit == 0 {
            f64::INFINITY
        } else {
            f64::NEG_INFINITY
        };
    }

    mantissa * power_of_two(target)
}

/// Robustly compute `value * 2^delta` for an arbitrary finite `f64`.
#[inline]
pub(crate) fn ldexp(value: f64, delta: i32) -> f64 {
    if value == 0.0 || !value.is_finite() {
        return value;
    }
    let (mantissa, exponent) = decompose_f64(value);
    let target = exponent.saturating_add(delta);
    scale_canonical(mantissa, target)
}

/// A bounded-memory, order-stable sum in binary scientific notation.
#[derive(Clone, Copy, Debug)]
pub(crate) struct ScaledSum {
    mantissa: f64,
    exponent: i32,
}

impl ScaledSum {
    pub(crate) const ZERO: Self = Self { mantissa: 0.0, exponent: 0 };

    #[inline]
    pub(crate) fn is_zero(self) -> bool {
        self.mantissa == 0.0
    }

    /// Add an already normalized non-negative coefficient.
    #[inline]
    pub(crate) fn add_positive_normalized(&mut self, mantissa: f64, exponent: i32) {
        debug_assert!(mantissa.is_sign_positive() && mantissa >= 0.5 && mantissa < 1.0);

        if self.mantissa == 0.0 {
            *self = Self { mantissa, exponent };
            return;
        }

        let common_exponent = self.exponent.max(exponent);
        let accumulator_coefficient = if self.exponent >= exponent {
            self.mantissa
        } else {
            scale_canonical(self.mantissa, self.exponent.saturating_sub(common_exponent))
        };
        let incoming_coefficient = if exponent >= self.exponent {
            mantissa
        } else {
            scale_canonical(mantissa, exponent.saturating_sub(common_exponent))
        };

        let sum = accumulator_coefficient + incoming_coefficient;
        if sum >= 1.0 {
            self.mantissa = sum * 0.5;
            self.exponent = common_exponent.saturating_add(1);
        } else {
            self.mantissa = sum;
            self.exponent = common_exponent;
        }
    }

    /// Add an already normalized signed coefficient.
    #[inline]
    pub(crate) fn add_signed_normalized(&mut self, mantissa: f64, exponent: i32) {
        debug_assert!(mantissa != 0.0 && mantissa.abs() >= 0.5 && mantissa.abs() < 1.0);

        if self.mantissa == 0.0 {
            *self = Self { mantissa, exponent };
            return;
        }

        let common_exponent = self.exponent.max(exponent);
        let accumulator_coefficient = if self.exponent >= exponent {
            self.mantissa
        } else {
            scale_canonical(self.mantissa, self.exponent.saturating_sub(common_exponent))
        };
        let incoming_coefficient = if exponent >= self.exponent {
            mantissa
        } else {
            scale_canonical(mantissa, exponent.saturating_sub(common_exponent))
        };

        let sum = accumulator_coefficient + incoming_coefficient;
        if sum == 0.0 {
            *self = Self::ZERO;
            return;
        }

        let (normalized, normalization_exponent) = decompose_f64(sum);
        self.mantissa = normalized;
        self.exponent = common_exponent.saturating_add(normalization_exponent);
    }

    /// Add `coefficient * 2^base_exponent` for a positive raw coefficient.
    #[inline]
    pub(crate) fn add_raw_positive(&mut self, coefficient: f64, base_exponent: i32) {
        let (mantissa, exponent) = decompose_f64(coefficient);
        self.add_positive_normalized(
            mantissa,
            base_exponent.saturating_add(exponent),
        );
    }

    /// Add `coefficient * 2^base_exponent` for a signed raw coefficient.
    #[inline]
    pub(crate) fn add_raw_signed(&mut self, coefficient: f64, base_exponent: i32) {
        let (mantissa, exponent) = decompose_f64(coefficient);
        self.add_signed_normalized(
            mantissa,
            base_exponent.saturating_add(exponent),
        );
    }

    /// Merge another positive sum into this one.
    #[inline]
    pub(crate) fn merge_positive(&mut self, other: &Self) {
        if !other.is_zero() {
            self.add_positive_normalized(other.mantissa, other.exponent);
        }
    }

    /// Merge another signed sum into this one.
    #[inline]
    pub(crate) fn merge_signed(&mut self, other: &Self) {
        if !other.is_zero() {
            self.add_signed_normalized(other.mantissa, other.exponent);
        }
    }

    /// Compute `numerator / denominator` without materializing either sum as
    /// a possibly overflowing `f64`.
    #[inline]
    pub(crate) fn ratio(numerator: &Self, denominator: &Self) -> f64 {
        debug_assert!(!denominator.is_zero(), "scaled ratio requires nonzero denominator");
        if numerator.is_zero() {
            return 0.0;
        }
        let coefficient = numerator.mantissa / denominator.mantissa;
        let exponent_delta = numerator.exponent.saturating_sub(denominator.exponent);
        ldexp(coefficient, exponent_delta)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn decomposition_round_trips_extreme_values() {
        for value in [
            0.0_f64,
            5e-324,
            1e-150,
            0.5,
            1.0,
            2.0,
            1e150,
            f64::MAX,
            -1e-150,
            -f64::MAX,
        ] {
            if value == 0.0 {
                let (mantissa, exponent) = decompose_f64(value);
                assert_eq!(mantissa, 0.0);
                assert_eq!(exponent, 0);
                continue;
            }
            let (mantissa, exponent) = decompose_f64(value);
            let reconstructed = ldexp(mantissa, exponent);
            assert_eq!(reconstructed.to_bits(), value.to_bits());
        }
    }

    #[test]
    fn scaled_sum_handles_product_span_without_overflow() {
        let mut sum = ScaledSum::ZERO;
        sum.add_raw_positive(1e150 * 1e150, 0);
        sum.add_raw_positive(1e-150 * 1e-150, 0);
        assert!(sum.mantissa.is_finite());
        assert!(sum.exponent > 0);
    }
}
