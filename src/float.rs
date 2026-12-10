use crate::model::FloatWidth;

pub(crate) fn decode_half(bits: u16) -> f64 {
    let sign = u64::from((bits >> 15) & 1);
    let exponent = ((bits >> 10) & 0x1F) as i32;
    let fraction = u32::from(bits & 0x03FF);

    let magnitude = if exponent == 0 {
        if fraction == 0 {
            0.0
        } else {
            f64::from(fraction) * 2.0_f64.powi(-24)
        }
    } else if exponent == 31 {
        if fraction == 0 {
            f64::INFINITY
        } else {
            f64::NAN
        }
    } else {
        let significand = fraction + 1024;
        f64::from(significand) * 2.0_f64.powi(exponent - 25)
    };

    if sign == 1 {
        -magnitude
    } else {
        magnitude
    }
}

fn half_bits_exact(value: f64) -> Option<u16> {
    if value == 0.0 {
        return Some(if value.is_sign_negative() {
            0x8000
        } else {
            0
        });
    }
    if !value.is_finite() {
        return None;
    }

    let bits = value.to_bits();
    let sign = ((bits >> 63) as u16) << 15;
    let exponent_field = ((bits >> 52) & 0x07FF) as i32;
    let fraction = bits & 0x000F_FFFF_FFFF_FFFF;

    if exponent_field > 0 {
        let unbiased = exponent_field - 1023;
        if (-14..=15).contains(&unbiased) {
            let discarded = 1u64 << 42;
            if fraction & (discarded - 1) == 0 {
                let half_fraction = (fraction >> 42) as u16;
                let half_exponent = ((unbiased + 15) as u16) << 10;
                return Some(sign | half_exponent | half_fraction);
            }
        } else if (-24..=-15).contains(&unbiased) {
            let significand = (1u64 << 52) | fraction;
            let shift = (28 - unbiased) as u32;
            let mask = (1u64 << shift) - 1;
            if significand & mask == 0 {
                let half_fraction = (significand >> shift) as u16;
                if (1..=0x03FF).contains(&half_fraction) {
                    return Some(sign | half_fraction);
                }
            }
        }
    }

    None
}

fn nan_can_trim(fraction: u64, wide_fraction_bits: u8, narrow_fraction_bits: u8) -> bool {
    let removed_bits = u32::from(wide_fraction_bits - narrow_fraction_bits);
    fraction & ((1u64 << removed_bits) - 1) == 0
}

pub(crate) fn is_canonical_float(width: FloatWidth, raw_bits: u64) -> bool {
    match width {
        FloatWidth::Half => true,
        FloatWidth::Single => {
            let bits = raw_bits as u32;
            let exponent = (bits >> 23) & 0xFF;
            let fraction = u64::from(bits & 0x007F_FFFF);

            if exponent == 0xFF {
                if fraction == 0 {
                    return false;
                }
                return !nan_can_trim(fraction, 23, 10);
            }

            let value = f32::from_bits(bits) as f64;
            half_bits_exact(value).is_none()
        }
        FloatWidth::Double => {
            let exponent = ((raw_bits >> 52) & 0x07FF) as u32;
            let fraction = raw_bits & 0x000F_FFFF_FFFF_FFFF;

            if exponent == 0x07FF {
                if fraction == 0 {
                    return false;
                }
                let trims_to_half = nan_can_trim(fraction, 52, 10);
                let trims_to_single = nan_can_trim(fraction, 52, 23);
                return !trims_to_half && !trims_to_single;
            }

            let value = f64::from_bits(raw_bits);
            if half_bits_exact(value).is_some() {
                return false;
            }
            if (value as f32) as f64 == value {
                return false;
            }
            true
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn half_roundtrips_common_values() {
        assert_eq!(decode_half(0x3C00), 1.0);
        assert_eq!(decode_half(0x0000), 0.0);
        assert!(decode_half(0x8000).is_sign_negative());
        assert_eq!(decode_half(0x7C00), f64::INFINITY);
        assert!(decode_half(0x7E00).is_nan());
    }

    #[test]
    fn rejects_wider_encodings_of_half_values() {
        assert!(!is_canonical_float(FloatWidth::Single, 0x3F80_0000));
        assert!(!is_canonical_float(FloatWidth::Double, 0x3FF0_0000_0000_0000));
        assert!(is_canonical_float(FloatWidth::Half, 0x3C00));
        assert!(!is_canonical_float(FloatWidth::Single, 0x0000_0000));
        assert!(!is_canonical_float(FloatWidth::Double, 0x8000_0000_0000_0000));
    }

    #[test]
    fn accepts_single_only_value_in_double() {
        let single_bits = 0x4049_0FDB_u32;
        let value = f32::from_bits(single_bits) as f64;
        let double_bits = value.to_bits();
        assert!(!is_canonical_float(FloatWidth::Double, double_bits));
        assert!(is_canonical_float(
            FloatWidth::Single,
            u64::from(single_bits)
        ));
    }

    #[test]
    fn canonical_nan_width_trimming() {
        assert!(!is_canonical_float(FloatWidth::Single, 0x7FC0_0000));
        assert!(!is_canonical_float(
            FloatWidth::Double,
            0x7FF8_0000_0000_0000
        ));
        assert!(is_canonical_float(FloatWidth::Half, 0x7E00));
        assert!(is_canonical_float(FloatWidth::Single, 0x7F80_0001));
    }
}
