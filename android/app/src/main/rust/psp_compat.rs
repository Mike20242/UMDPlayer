//! Shared `#![no_std]` helpers adapted from AndrewAltimit/rust-psp examples
//! (`examples/rainbow/src/main.rs` and `examples/cube/src/main.rs`) for UMDPlayer.

#[repr(C)]
#[derive(Copy, Clone)]
pub struct Vertex {
    pub x: f32,
    pub y: f32,
    pub z: f32,
}

/// Rainbow color wheel adapted from AndrewAltimit/rust-psp `examples/rainbow/src/main.rs`.
/// Returns (r, g, b).
#[inline]
pub fn wheel(mut pos: u8) -> (u8, u8, u8) {
    pos = 255u8.wrapping_sub(pos);
    if pos < 85 {
        (255u8.saturating_sub(pos.saturating_mul(3)), 0, pos.saturating_mul(3))
    } else if pos < 170 {
        pos -= 85;
        (0, pos.saturating_mul(3), 255u8.saturating_sub(pos.saturating_mul(3)))
    } else {
        pos -= 170;
        (pos.saturating_mul(3), 255u8.saturating_sub(pos.saturating_mul(3)), 0)
    }
}

#[inline]
pub fn absf(v: f32) -> f32 {
    if v < 0.0 { -v } else { v }
}

#[inline]
pub fn minf(a: f32, b: f32) -> f32 {
    if a < b { a } else { b }
}

#[inline]
pub fn maxf(a: f32, b: f32) -> f32 {
    if a > b { a } else { b }
}

#[inline]
pub fn ceilf(v: f32) -> f32 {
    let i = v as i32;
    if v > i as f32 { (i + 1) as f32 } else { i as f32 }
}

#[inline]
pub fn clamp01(v: f32) -> f32 {
    if v < 0.0 { 0.0 } else if v > 1.0 { 1.0 } else { v }
}

#[inline]
pub fn smoothstep(e0: f32, e1: f32, x: f32) -> f32 {
    let t = clamp01((x - e0) / (e1 - e0));
    t * t * (3.0 - 2.0 * t)
}

#[inline]
pub fn lerp(a: f32, b: f32, t: f32) -> f32 {
    a + (b - a) * t
}

/// Fast sine approximation for smooth real-time visuals.
#[inline]
pub fn fast_sin(mut x: f32) -> f32 {
    const PI: f32 = core::f32::consts::PI;
    const TWO_PI: f32 = 2.0 * PI;
    let k = (x / TWO_PI) as i32;
    x -= (k as f32) * TWO_PI;
    if x > PI { x -= TWO_PI; }
    if x < -PI { x += TWO_PI; }
    let y = (4.0 / PI) * x - (4.0 / (PI * PI)) * x * absf(x);
    0.225 * (y * absf(y) - y) + y
}

#[inline]
pub fn fast_cos(x: f32) -> f32 {
    fast_sin(x + core::f32::consts::FRAC_PI_2)
}

/// Clean sine approximation for crystal-pure audio synthesis (`x` in radians).
#[inline]
pub fn sin_audio(mut x: f32) -> f32 {
    const PI: f32 = core::f32::consts::PI;
    const TWO_PI: f32 = 2.0 * PI;
    let k = (x / TWO_PI) as i32;
    x -= (k as f32) * TWO_PI;
    if x > PI { x -= TWO_PI; }
    if x < -PI { x += TWO_PI; }
    if x > core::f32::consts::FRAC_PI_2 {
        x = PI - x;
    } else if x < -core::f32::consts::FRAC_PI_2 {
        x = -PI - x;
    }
    let x2 = x * x;
    x * (1.0 - x2 * (0.16666667 - x2 * (0.00833333 - x2 * 0.00019841)))
}

/// Smooth monotonic approximation to `exp(-d)` for `d >= 0`.
#[inline]
pub fn exp_neg(d: f32) -> f32 {
    if d <= 0.0 { return 1.0; }
    if d >= 18.0 { return 0.0; }
    let t = 1.0 / (1.0 + d * 0.0625);
    let t2 = t * t;
    let t4 = t2 * t2;
    let t8 = t4 * t4;
    t8 * t8
}

/// Soft saturation limiter so summed chimes stay lush and never clip.
#[inline]
pub fn soft_limit(x: f32) -> f32 {
    let a = absf(x);
    if a < 0.65 {
        x
    } else {
        let sign = if x >= 0.0 { 1.0 } else { -1.0 };
        let over = a - 0.65;
        sign * (0.65 + over / (1.0 + over * 2.8))
    }
}
