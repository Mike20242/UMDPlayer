//! Rust-PSP inspired easter egg fanfare module for UMDPlayer.
//!
//! Triggered when the user taps the "UMDPlayer" badge 10 times on the main
//! screen. Synthesizes an upbeat stereo handheld-style victory fanfare and
//! exposes rainbow color-wheel cycling adapted from AndrewAltimit/rust-psp
//! `examples/rainbow/src/main.rs`.

use crate::psp_compat::{clamp01, exp_neg, sin_audio, smoothstep, soft_limit, wheel};

/// Return an ARGB8888 rainbow color for `step` using the rust-psp `wheel()`.
#[unsafe(no_mangle)]
pub extern "C" fn umd_easter_egg_color(step: u8) -> u32 {
    let (r, g, b) = wheel(step);
    0xFF00_0000u32 | ((r as u32) << 16) | ((g as u32) << 8) | (b as u32)
}

/// Bright retro-bell / pulse-ish tone with soft harmonics and stereo pan.
#[inline]
fn fanfare_note(
    t: f32,
    start: f32,
    hold: f32,
    freq: f32,
    amp: f32,
    decay: f32,
    pan: f32,
    bright: f32,
) -> (f32, f32) {
    let dt = t - start;
    if dt <= 0.0 || dt > hold + 1.8 {
        return (0.0, 0.0);
    }
    const TWO_PI: f32 = 2.0 * core::f32::consts::PI;
    let atk = clamp01(dt / 0.008);
    let rel = if dt <= hold {
        1.0
    } else {
        exp_neg((dt - hold) * decay)
    };
    let env = atk * atk * (3.0 - 2.0 * atk) * rel;

    // Gentle celebratory vibrato on sustained finale notes
    let vib = if dt > 0.14 && hold > 0.35 {
        1.0 + 0.0045 * sin_audio(TWO_PI * 5.8 * (dt - 0.14))
    } else {
        1.0
    };
    let ph = TWO_PI * freq * vib * dt;
    let ov_env = exp_neg(dt * 3.8);

    // Warm triangle-ish odd harmonics blended with crystalline bell shimmer
    let s = sin_audio(ph) * 0.68
          + sin_audio(ph * 2.001) * (0.18 * bright) * (0.35 + 0.65 * ov_env)
          + sin_audio(ph * 3.0) * (0.11 * bright)
          + sin_audio(ph * 4.003) * (0.05 * bright) * ov_env;

    let v = s * env * amp;
    let gl = 0.7071 * (1.0 - pan * 0.55);
    let gr = 0.7071 * (1.0 + pan * 0.55);
    (v * gl, v * gr)
}

/// Synthesize a cheerful ~2.20s stereo fanfare into interleaved S16 PCM (L, R).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umd_easter_egg_fanfare(
    out_pcm: *mut i16,
    num_frames: usize,
    sample_rate: u32,
) {
    if out_pcm.is_null() || num_frames == 0 || sample_rate == 0 {
        return;
    }
    let out = unsafe { core::slice::from_raw_parts_mut(out_pcm, num_frames * 2) };
    let sr = sample_rate as f32;
    let dur = num_frames as f32 / sr;

    // (start, hold, freq_hz, amp, decay, pan, bright)
    let lead: [(f32, f32, f32, f32, f32, f32, f32); 11] = [
        // Classic upbeat handheld discovery fanfare arpeggio (C major)
        (0.00, 0.09,  523.25, 0.22, 8.0, -0.35, 1.0), // C5
        (0.10, 0.09,  659.25, 0.23, 8.0,  0.30, 1.0), // E5
        (0.20, 0.09,  783.99, 0.24, 7.5, -0.20, 1.1), // G5
        (0.31, 0.16, 1046.50, 0.27, 6.2,  0.10, 1.2), // C6
        (0.50, 0.10,  783.99, 0.22, 7.5, -0.25, 1.0), // G5 bounce
        // Grand resolving C-major sparkle chord
        (0.64, 0.72,  261.63, 0.18, 2.5,  0.00, 0.5), // C4 warm root
        (0.64, 0.65,  523.25, 0.16, 2.7, -0.42, 0.8), // C5
        (0.64, 0.68,  659.25, 0.18, 2.6,  0.42, 0.9), // E5
        (0.64, 0.70,  783.99, 0.18, 2.5, -0.18, 0.9), // G5
        (0.64, 0.78, 1046.50, 0.22, 2.3,  0.18, 1.1), // C6
        // Final twinkling grace sparkle
        (0.92, 0.45, 1318.51, 0.11, 3.0,  0.35, 1.2), // E6
    ];

    for i in 0..num_frames {
        let t = i as f32 / sr;
        let mut l = 0.0f32;
        let mut r = 0.0f32;

        // Play lead notes + a crisp soft stereo echo tail
        for &(start, hold, freq, amp, decay, pan, bright) in &lead {
            let dry = fanfare_note(t, start, hold, freq, amp, decay, pan, bright);
            let e1 = fanfare_note(t, start + 0.14, hold * 0.8, freq, amp * 0.20, decay * 0.9, -pan * 0.75, 0.6);
            l += dry.0 + e1.0;
            r += dry.1 + e1.1;
        }

        // Low celebratory bass punch on the finale chord (C3)
        let bass = fanfare_note(t, 0.64, 0.55, 130.81, 0.22, 2.8, 0.0, 0.2);
        l += bass.0;
        r += bass.1;

        let m_in = smoothstep(0.0, 0.012, t);
        let m_out = 1.0 - smoothstep(dur - 0.28, dur, t);
        let master = m_in * m_out * 0.92;

        out[i * 2] = (soft_limit(l * master) * 32767.0) as i16;
        out[i * 2 + 1] = (soft_limit(r * master) * 32767.0) as i16;
    }
}
