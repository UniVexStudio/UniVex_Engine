// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//! Feature quantization: IEEE half floats and 8-bit affine values.

/// The largest finite half-float value.
pub const F16_MAX: f32 = 65504.0;

/// Converts to half-float bits, rounding to nearest even. Values beyond the half range clamp to the largest finite
/// half (a stored feature is never an infinity); NaN is the caller's to exclude.
pub fn f32_to_f16_bits(value: f32) -> u16 {
    let bits = value.to_bits();
    let sign = ((bits >> 16) & 0x8000) as u16;
    let magnitude = value.abs();
    if magnitude >= F16_MAX {
        return sign | 0x7BFF;
    }
    let exponent = ((bits >> 23) & 0xFF) as i32 - 127;
    if exponent < -25 {
        return sign; // rounds to zero
    }
    let mantissa = bits & 0x007F_FFFF;
    if exponent < -14 {
        // A half subnormal: the implicit leading one joins the mantissa and the result shifts right.
        let full = mantissa | 0x0080_0000;
        let shift = (-14 - exponent) as u32 + 13;
        let mut half = full >> shift;
        let remainder = full & ((1u32 << shift) - 1);
        let halfway = 1u32 << (shift - 1);
        if remainder > halfway || (remainder == halfway && (half & 1) == 1) {
            half += 1;
        }
        return sign | half as u16;
    }
    let mut half = (((exponent + 15) as u32) << 10) | (mantissa >> 13);
    let remainder = mantissa & 0x1FFF;
    if remainder > 0x1000 || (remainder == 0x1000 && (half & 1) == 1) {
        half += 1; // a carry into the exponent is correct, and cannot pass 0x7BFF because of the clamp above
    }
    sign | half as u16
}

/// Converts half-float bits back to `f32` (exact).
pub fn f16_bits_to_f32(bits: u16) -> f32 {
    let sign = ((bits & 0x8000) as u32) << 16;
    let exponent = ((bits >> 10) & 0x1F) as u32;
    let mantissa = (bits & 0x03FF) as u32;
    if exponent == 0 {
        if mantissa == 0 {
            return f32::from_bits(sign);
        }
        // Subnormal: mantissa * 2^-24.
        let magnitude = (mantissa as f32) * (1.0 / 16_777_216.0);
        return if sign != 0 { -magnitude } else { magnitude };
    }
    if exponent == 31 {
        return f32::from_bits(sign | 0x7F80_0000 | (mantissa << 13));
    }
    f32::from_bits(sign | ((exponent + 112) << 23) | (mantissa << 13))
}

/// Quantizes `value` to 0..=255 over `[minimum, minimum + 255 * step]`. A zero step maps everything to 0.
pub fn quantize_u8(value: f32, minimum: f32, step: f32) -> u8 {
    if !(step > 0.0) {
        return 0;
    }
    let scaled = (value - minimum) / step + 0.5;
    if scaled <= 0.0 {
        0
    } else if scaled >= 255.0 {
        255
    } else {
        scaled as u8
    }
}

/// The value an 8-bit code stands for.
pub fn dequantize_u8(code: u8, minimum: f32, step: f32) -> f32 {
    minimum + (code as f32) * step
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn known_half_values() {
        let cases: [(f32, u16); 12] = [
            (0.0, 0x0000),
            (-0.0, 0x8000),
            (1.0, 0x3C00),
            (-2.0, 0xC000),
            (0.5, 0x3800),
            (65504.0, 0x7BFF),
            (6.103_515_6e-5, 0x0400),     // smallest normal
            (5.960_464_5e-8, 0x0001),     // smallest subnormal
            (0.333_251_95, 0x3555),
            (1.0009766, 0x3C01),
            (100000.0, 0x7BFF),           // clamps, never infinity
            (-100000.0, 0xFBFF),
        ];
        for (value, bits) in cases {
            assert_eq!(f32_to_f16_bits(value), bits, "{value}");
        }
    }

    #[test]
    fn every_half_value_round_trips() {
        for bits in 0u16..=0xFFFF {
            let exponent = (bits >> 10) & 0x1F;
            if exponent == 31 {
                continue; // infinities and NaNs are never produced
            }
            let value = f16_bits_to_f32(bits);
            let back = f32_to_f16_bits(value);
            assert_eq!(back, bits, "{bits:#06x} -> {value}");
        }
    }

    #[test]
    fn rounds_to_nearest_even_and_stays_close() {
        // Halfway between 1.0 (0x3C00) and the next half rounds to even (0x3C00); just above rounds up.
        assert_eq!(f32_to_f16_bits(1.0 + 2.0f32.powi(-11)), 0x3C00);
        assert_eq!(f32_to_f16_bits(1.0 + 2.0f32.powi(-11) + 2.0f32.powi(-20)), 0x3C01);
        let mut value = -60000.0f32;
        while value < 60000.0 {
            let decoded = f16_bits_to_f32(f32_to_f16_bits(value));
            let tolerance = value.abs() * 2.0f32.powi(-11) + 3.0e-8;
            assert!((decoded - value).abs() <= tolerance, "{value} -> {decoded}");
            value += 37.123;
        }
        let mut small = 1.0e-7f32;
        while small < 1.0e-3 {
            let decoded = f16_bits_to_f32(f32_to_f16_bits(small));
            assert!((decoded - small).abs() <= small * 2.0f32.powi(-10) + 3.0e-8, "{small} -> {decoded}");
            small *= 1.21;
        }
    }

    #[test]
    fn u8_quantization_error_is_at_most_half_a_step() {
        let (minimum, maximum) = (-3.5f32, 5.25f32);
        let step = (maximum - minimum) / 255.0;
        let mut value = minimum;
        while value <= maximum {
            let code = quantize_u8(value, minimum, step);
            let error = (dequantize_u8(code, minimum, step) - value).abs();
            assert!(error <= step * 0.5 + 1.0e-6, "{value}: {error}");
            value += 0.00731;
        }
        assert_eq!(quantize_u8(minimum - 10.0, minimum, step), 0);
        assert_eq!(quantize_u8(maximum + 10.0, minimum, step), 255);
        assert_eq!(quantize_u8(1.0, 1.0, 0.0), 0);
        assert_eq!(dequantize_u8(0, 1.0, 0.0), 1.0);
    }
}
