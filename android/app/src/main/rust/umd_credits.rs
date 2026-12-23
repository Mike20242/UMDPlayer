//! Pure-Rust `#![no_std]` ambient credits music loop for UMDPlayer's About screen.
//!
//! Synthesizes a warm, nostalgic, seamlessly looping stereo theme using gentle
//! detuned pads, soft electric-piano arpeggios, a tender celesta melody, and
//! subtle bass roots — zero external dependencies or copyrighted assets.

use crate::psp_compat::{clamp01, exp_neg, sin_audio, soft_limit};

const TWO_PI: f32 = 2.0 * core::f32::consts::PI;

/// Wrap elapsed delta onto `[0, loop_dur)` so notes & reverb tails loop seamlessly.
#[inline]
fn wrap_dt(t: f32, start: f32, loop_dur: f32) -> f32 {
    let mut dt = t - start;
    if dt < 0.0 {
        dt += loop_dur;
    } else if dt >= loop_dur {
        dt -= loop_dur;
    }
    dt
}

/// Soft bell / Rhodes-like plucked tone with gentle overtone decay.
#[inline]
fn bell_tone(
    t: f32,
    start: f32,
    freq: f32,
    amp: f32,
    decay: f32,
    pan: f32,
    loop_dur: f32,
) -> (f32, f32) {
    let dt = wrap_dt(t, start, loop_dur);
    if dt > 4.2 {
        return (0.0, 0.0);
    }
    let atk = clamp01(dt / 0.018);
    let env = atk * atk * (3.0 - 2.0 * atk) * exp_neg(dt * decay);
    let ph = TWO_PI * freq * dt;
    let ov = exp_neg(dt * (decay * 2.1));
    let s = sin_audio(ph) * 0.72
        + sin_audio(ph * 2.0008) * 0.19 * (0.25 + 0.75 * ov)
        + sin_audio(ph * 3.0) * 0.06 * ov;
    let v = s * env * amp;
    let gl = 0.7071 * (1.0 - pan * 0.62);
    let gr = 0.7071 * (1.0 + pan * 0.62);
    (v * gl, v * gr)
}

/// Warm evolving stereo pad note crossfading smoothly across one bar.
#[inline]
fn pad_voice(t: f32, bar_start: f32, bar_len: f32, freq: f32, amp: f32, pan: f32, loop_dur: f32) -> (f32, f32) {
    let dt = wrap_dt(t, bar_start, loop_dur);
    let span = bar_len + 0.9; // gentle crossfade overlap into next chord
    if dt > span {
        return (0.0, 0.0);
    }
    let x = clamp01(dt / span);
    // Smooth raised-cosine-like envelope via sin(pi * x)
    let env = sin_audio(core::f32::consts::PI * x);
    let env2 = env * env;

    // Slight chorus detuning across L/R for spacious cinema feel
    let ph_l = TWO_PI * (freq * 0.9985) * t;
    let ph_r = TWO_PI * (freq * 1.0015) * t;
    let sl = sin_audio(ph_l) * 0.78 + sin_audio(ph_l * 2.0) * 0.14;
    let sr = sin_audio(ph_r) * 0.78 + sin_audio(ph_r * 2.0) * 0.14;

    let gl = 0.7071 * (1.0 - pan * 0.35);
    let gr = 0.7071 * (1.0 + pan * 0.35);
    (sl * env2 * amp * gl, sr * env2 * amp * gr)
}

/// Synthesize a seamless ~16-second stereo credits theme into interleaved S16 PCM.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umd_credits_synth_music(
    out_pcm: *mut i16,
    num_frames: usize,
    sample_rate: u32,
) {
    if out_pcm.is_null() || num_frames == 0 || sample_rate == 0 {
        return;
    }
    let out = unsafe { core::slice::from_raw_parts_mut(out_pcm, num_frames * 2) };
    let sr = sample_rate as f32;
    let loop_dur = num_frames as f32 / sr;
    let bar = loop_dur / 8.0; // 8 chords (~2.0s each at 16s loop)

    // Nostalgic warm progression (Fmaj7 -> G6 -> Em7 -> Am9 -> Dm9 -> G13 -> Cmaj9 -> G/B)
    let chords: [[f32; 4]; 8] = [
        [174.61, 220.00, 261.63, 329.63], // Fmaj7: F3 A3 C4 E4
        [196.00, 246.94, 293.66, 329.63], // G6:    G3 B3 D4 E4
        [164.81, 196.00, 246.94, 293.66], // Em7:   E3 G3 B3 D4
        [220.00, 261.63, 329.63, 392.00], // Am7:   A3 C4 E4 G4
        [146.83, 220.00, 261.63, 329.63], // Dm9:   D3 A3 C4 E4
        [196.00, 246.94, 293.66, 329.63], // G6:    G3 B3 D4 E4
        [130.81, 196.00, 246.94, 293.66], // Cmaj9: C3 G3 B3 D4
        [123.47, 196.00, 246.94, 329.63], // G/B:   B2 G3 B3 E4
    ];

    // Gentle singing melody (bar_offset_in_beats, freq_hz, amp, pan)
    // Total 32 beats (4 beats per bar).
    let melody: [(f32, f32, f32, f32); 16] = [
        (0.0,  659.25, 0.125, -0.15), // E5
        (2.0,  587.33, 0.110,  0.15), // D5
        (4.0,  659.25, 0.120, -0.10), // E5
        (6.0,  783.99, 0.135,  0.18), // G5
        (8.0,  659.25, 0.115, -0.12), // E5
        (10.0, 587.33, 0.110,  0.12), // D5
        (12.0, 523.25, 0.130, -0.18), // C5
        (15.0, 493.88, 0.100,  0.10), // B4
        (16.0, 523.25, 0.125, -0.15), // C5
        (18.0, 659.25, 0.130,  0.15), // E5
        (20.0, 587.33, 0.120, -0.10), // D5
        (22.0, 493.88, 0.110,  0.18), // B4
        (24.0, 523.25, 0.135,  0.00), // C5 home
        (26.5, 659.25, 0.100,  0.22), // E5 lift
        (28.0, 587.33, 0.115, -0.18), // D5 sigh
        (30.5, 493.88, 0.095,  0.12), // B4 lead back to Fmaj7
    ];
    let beat_len = loop_dur / 32.0;

    for i in 0..num_frames {
        let t = i as f32 / sr;
        let mut l = 0.0f32;
        let mut r = 0.0f32;

        // 1. Lush warm chord pads + soft low bass root
        for (bi, ch) in chords.iter().enumerate() {
            let bs = bi as f32 * bar;
            let p0 = pad_voice(t, bs, bar, ch[0] * 0.5, 0.085,  0.00, loop_dur);
            let p1 = pad_voice(t, bs, bar, ch[1],       0.055, -0.35, loop_dur);
            let p2 = pad_voice(t, bs, bar, ch[2],       0.055,  0.35, loop_dur);
            let p3 = pad_voice(t, bs, bar, ch[3],       0.048, -0.18, loop_dur);
            l += p0.0 + p1.0 + p2.0 + p3.0;
            r += p0.1 + p1.1 + p2.1 + p3.1;

            // Delicate Rhodes/celesta arpeggio notes across each bar
            let arp_order = [0usize, 1, 2, 3];
            for (k, &ni) in arp_order.iter().enumerate() {
                let ns = bs + k as f32 * (bar * 0.25);
                let pan = (k as f32 - 1.5) * 0.28;
                let a = bell_tone(t, ns, ch[ni] * 2.0, 0.058, 1.8, pan, loop_dur);
                l += a.0;
                r += a.1;
            }
        }

        // 2. Singing lead melody + soft ping-pong stereo delay
        for &(beat, freq, amp, pan) in &melody {
            let start = beat * beat_len;
            let dry = bell_tone(t, start, freq, amp, 1.45, pan, loop_dur);
            let echo = bell_tone(t, start + beat_len * 0.75, freq, amp * 0.26, 1.9, -pan * 0.8, loop_dur);
            l += dry.0 + echo.0;
            r += dry.1 + echo.1;
        }

        // Subtle warm master level (gentle background music that doesn't overpower)
        let master = 0.88;
        out[i * 2] = (soft_limit(l * master) * 32767.0) as i16;
        out[i * 2 + 1] = (soft_limit(r * master) * 32767.0) as i16;
    }
}
