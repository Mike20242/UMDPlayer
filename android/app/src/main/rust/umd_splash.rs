//! Pure Rust PSP-inspired startup animation frame renderer for UMDPlayer.
//!
//! Renders into a 480x272 RGBA8888 framebuffer (matching the PSP's native
//! SCREEN_WIDTH x SCREEN_HEIGHT). Ports/adapts:
//!   - `wheel()` rainbow spectrum from AndrewAltimit/rust-psp `examples/rainbow/src/main.rs`
//!   - 3D `Vertex` rotation & perspective projection from `examples/cube/src/main.rs`
//!
//! Zero external crates, `#![no_std]`; compiles directly with:
//!   rustc --edition=2024 --target aarch64-linux-android --crate-type staticlib -C opt-level=3 -C panic=abort umd_splash.rs

#![no_std]

#[panic_handler]
fn panic(_info: &core::panic::PanicInfo) -> ! {
    loop {}
}

pub const SCREEN_WIDTH: usize = 480;
pub const SCREEN_HEIGHT: usize = 272;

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
fn wheel(mut pos: u8) -> (u8, u8, u8) {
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
fn absf(v: f32) -> f32 {
    if v < 0.0 { -v } else { v }
}

#[inline]
fn minf(a: f32, b: f32) -> f32 {
    if a < b { a } else { b }
}

#[inline]
fn maxf(a: f32, b: f32) -> f32 {
    if a > b { a } else { b }
}

#[inline]
fn ceilf(v: f32) -> f32 {
    let i = v as i32;
    if v > i as f32 { (i + 1) as f32 } else { i as f32 }
}

#[inline]
fn clamp01(v: f32) -> f32 {
    if v < 0.0 { 0.0 } else if v > 1.0 { 1.0 } else { v }
}

#[inline]
fn smoothstep(e0: f32, e1: f32, x: f32) -> f32 {
    let t = clamp01((x - e0) / (e1 - e0));
    t * t * (3.0 - 2.0 * t)
}

#[inline]
fn lerp(a: f32, b: f32, t: f32) -> f32 {
    a + (b - a) * t
}

/// Fast sine approximation (accurate enough for smooth 60 FPS waves & rotations).
#[inline]
fn fast_sin(mut x: f32) -> f32 {
    const PI: f32 = core::f32::consts::PI;
    const TWO_PI: f32 = 2.0 * PI;
    // Wrap into [-PI, PI]
    let k = (x / TWO_PI) as i32;
    x -= (k as f32) * TWO_PI;
    if x > PI { x -= TWO_PI; }
    if x < -PI { x += TWO_PI; }
    let y = (4.0 / PI) * x - (4.0 / (PI * PI)) * x * absf(x);
    0.225 * (y * absf(y) - y) + y
}

#[inline]
fn fast_cos(x: f32) -> f32 {
    fast_sin(x + core::f32::consts::FRAC_PI_2)
}

/// Rotate and perspective-project a 3D Vertex (adapted from rust-psp `examples/cube`).
#[inline]
fn project_vertex(v: Vertex, rx: f32, ry: f32, scale: f32, cx: f32, cy: f32) -> (f32, f32, f32) {
    let sx = fast_sin(rx);
    let cxr = fast_cos(rx);
    let sy = fast_sin(ry);
    let cyr = fast_cos(ry);

    // Rotate around Y then X
    let x1 = v.x * cyr + v.z * sy;
    let z1 = -v.x * sy + v.z * cyr;
    let y2 = v.y * cxr - z1 * sx;
    let z2 = v.y * sx + z1 * cxr;

    let dist = 3.2;
    let inv_z = 1.0 / maxf(dist + z2, 0.5);
    (cx + x1 * scale * inv_z, cy + y2 * scale * inv_z, z2)
}

#[inline]
fn put_pixel_add(buf: &mut [u8], x: i32, y: i32, r: f32, g: f32, b: f32) {
    if x < 0 || y < 0 || x >= SCREEN_WIDTH as i32 || y >= SCREEN_HEIGHT as i32 {
        return;
    }
    let idx = ((y as usize) * SCREEN_WIDTH + (x as usize)) * 4;
    let nr = minf(buf[idx] as f32 + r, 255.0) as u8;
    let ng = minf(buf[idx + 1] as f32 + g, 255.0) as u8;
    let nb = minf(buf[idx + 2] as f32 + b, 255.0) as u8;
    buf[idx] = nr;
    buf[idx + 1] = ng;
    buf[idx + 2] = nb;
    buf[idx + 3] = 255;
}

/// Draw a soft glowing line segment in the 480x272 RGBA buffer.
fn draw_glow_line(buf: &mut [u8], x0: f32, y0: f32, x1: f32, y1: f32, r: f32, g: f32, b: f32, alpha: f32) {
    let dx = x1 - x0;
    let dy = y1 - y0;
    let steps = ceilf(maxf(absf(dx), absf(dy))) as i32;
    if steps <= 0 || steps > 600 {
        return;
    }
    let sx = dx / (steps as f32);
    let sy = dy / (steps as f32);
    let mut x = x0;
    let mut y = y0;
    for _ in 0..=steps {
        let xi = x as i32;
        let yi = y as i32;
        put_pixel_add(buf, xi, yi, r * alpha, g * alpha, b * alpha);
        let soft = alpha * 0.35;
        put_pixel_add(buf, xi + 1, yi, r * soft, g * soft, b * soft);
        put_pixel_add(buf, xi - 1, yi, r * soft, g * soft, b * soft);
        put_pixel_add(buf, xi, yi + 1, r * soft, g * soft, b * soft);
        put_pixel_add(buf, xi, yi - 1, r * soft, g * soft, b * soft);
        x += sx;
        y += sy;
    }
}

/// Render one frame of the PSP-inspired UMDPlayer startup animation into `out_rgba`
/// (must be at least SCREEN_WIDTH * SCREEN_HEIGHT * 4 bytes, Android RGBA_8888 order).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umd_splash_render(out_rgba: *mut u8, len: usize, time_sec: f32) {
    let need = SCREEN_WIDTH * SCREEN_HEIGHT * 4;
    if out_rgba.is_null() || len < need {
        return;
    }
    let buf = unsafe { core::slice::from_raw_parts_mut(out_rgba, need) };

    let intro = smoothstep(0.0, 0.65, time_sec);
    let ring_in = smoothstep(0.20, 1.05, time_sec);
    let flare = {
        let f = 1.0 - absf((time_sec - 1.35) / 0.55);
        clamp01(f)
    };
    let cx = SCREEN_WIDTH as f32 * 0.5;
    let cy = SCREEN_HEIGHT as f32 * 0.42;

    // 1. Background gradient + flowing XMB-style ribbon waves tinted with rust-psp wheel()
    let t = time_sec;
    for y in 0..SCREEN_HEIGHT {
        let yf = y as f32 / SCREEN_HEIGHT as f32;
        let base_r = lerp(5.0, 16.0, yf) * intro;
        let base_g = lerp(9.0, 26.0, yf) * intro;
        let base_b = lerp(22.0, 58.0, yf) * intro;
        let row_off = y * SCREEN_WIDTH * 4;

        for x in 0..SCREEN_WIDTH {
            let xf = x as f32 / SCREEN_WIDTH as f32;
            let mut r = base_r;
            let mut g = base_g;
            let mut b = base_b;

            // Two flowing translucent XMB sine ribbons
            let w1 = 0.52 + 0.14 * fast_sin(xf * 4.2 + t * 1.4) + 0.05 * fast_sin(xf * 8.5 - t * 2.1);
            let d1 = absf(yf - w1);
            if d1 < 0.09 {
                let glow = 1.0 - d1 / 0.09;
                let g2 = glow * glow * intro * 0.55;
                let (wr, wg, wb) = wheel(((xf * 90.0 + t * 55.0) as u8).wrapping_add(145));
                r += lerp(60.0, wr as f32, 0.35) * g2;
                g += lerp(140.0, wg as f32, 0.35) * g2;
                b += lerp(255.0, wb as f32, 0.45) * g2;
            }

            let w2 = 0.58 + 0.12 * fast_cos(xf * 3.6 - t * 1.15) + 0.04 * fast_sin(xf * 7.2 + t * 1.8);
            let d2 = absf(yf - w2);
            if d2 < 0.075 {
                let glow = 1.0 - d2 / 0.075;
                let g2 = glow * glow * intro * 0.40;
                r += 90.0 * g2;
                g += 170.0 * g2;
                b += 255.0 * g2;
            }

            // Soft center spotlight behind UMD disc emblem
            let dx = (x as f32 - cx) / 145.0;
            let dy = (y as f32 - cy) / 95.0;
            let dsq = dx * dx + dy * dy;
            if dsq < 1.0 {
                let spot = (1.0 - dsq) * (1.0 - dsq) * ring_in * (0.35 + 0.35 * flare);
                r += 52.0 * spot;
                g += 128.0 * spot;
                b += 245.0 * spot;
            }

            let idx = row_off + x * 4;
            buf[idx] = minf(r, 255.0) as u8;
            buf[idx + 1] = minf(g, 255.0) as u8;
            buf[idx + 2] = minf(b, 255.0) as u8;
            buf[idx + 3] = 255;
        }
    }

    // 2. Horizontal PSP boot flare sweep right as the emblem locks in
    if flare > 0.01 {
        let fy = cy as i32;
        for dy in -6..=6 {
            let y = fy + dy;
            if y < 0 || y >= SCREEN_HEIGHT as i32 { continue; }
            let fall = 1.0 - (dy.abs() as f32 / 7.0);
            let alpha = fall * fall * flare * 0.72;
            for x in 60..(SCREEN_WIDTH as i32 - 60) {
                let xf = absf(x as f32 - cx) / (cx - 60.0);
                let hfade = maxf(1.0 - xf, 0.0);
                let a = alpha * hfade * hfade;
                put_pixel_add(buf, x, y, 160.0 * a, 210.0 * a, 255.0 * a);
            }
        }
    }

    // 3. 3D rotating UMD disc rings + play triangle (Vertex projection inspired by rust-psp cube)
    if ring_in > 0.01 {
        // Settle spin cleanly into a sleek front-facing disc
        let rx = lerp(1.15, 0.22, ring_in) + 0.08 * fast_sin(t * 2.2);
        let ry = lerp(2.20, 0.0, ring_in) + 0.28 * fast_sin(t * 1.3);
        let scale = lerp(55.0, 148.0, ring_in);
        let segs = 36;

        // Outer UMD ring with subtle rainbow wheel() accent
        let mut prev_o = project_vertex(Vertex { x: 1.0, y: 0.0, z: 0.0 }, rx, ry, scale, cx, cy);
        let mut prev_i = project_vertex(Vertex { x: 0.42, y: 0.0, z: 0.0 }, rx, ry, scale, cx, cy);
        for s in 1..=segs {
            let ang = (s as f32 / segs as f32) * 2.0 * core::f32::consts::PI;
            let ca = fast_cos(ang);
            let sa = fast_sin(ang);
            let cur_o = project_vertex(Vertex { x: ca, y: sa, z: 0.0 }, rx, ry, scale, cx, cy);
            let cur_i = project_vertex(Vertex { x: ca * 0.42, y: sa * 0.42, z: 0.0 }, rx, ry, scale, cx, cy);
            let (wr, wg, wb) = wheel(((s * 7) as u8).wrapping_add((t * 95.0) as u8));
            let r = lerp(120.0, wr as f32, 0.42);
            let g = lerp(195.0, wg as f32, 0.42);
            let b = lerp(255.0, wb as f32, 0.55);
            draw_glow_line(buf, prev_o.0, prev_o.1, cur_o.0, cur_o.1, r, g, b, ring_in * 0.95);
            draw_glow_line(buf, prev_i.0, prev_i.1, cur_i.0, cur_i.1, 180.0, 225.0, 255.0, ring_in * 0.85);
            prev_o = cur_o;
            prev_i = cur_i;
        }

        // Inner thin UMD shutter arc (back disc ring offset slightly in Z for 3D depth)
        let mut prev_b = project_vertex(Vertex { x: 0.86, y: 0.0, z: 0.20 }, rx, ry, scale, cx, cy);
        for s in 1..=segs {
            let ang = (s as f32 / segs as f32) * 2.0 * core::f32::consts::PI;
            let cur_b = project_vertex(
                Vertex { x: fast_cos(ang) * 0.86, y: fast_sin(ang) * 0.86, z: 0.20 },
                rx, ry, scale, cx, cy,
            );
            draw_glow_line(buf, prev_b.0, prev_b.1, cur_b.0, cur_b.1, 90.0, 165.0, 255.0, ring_in * 0.45);
            prev_b = cur_b;
        }

        // Center 3D play triangle
        let p0 = project_vertex(Vertex { x: -0.14, y: -0.22, z: -0.05 }, rx, ry, scale, cx, cy);
        let p1 = project_vertex(Vertex { x:  0.24, y:  0.00, z: -0.05 }, rx, ry, scale, cx, cy);
        let p2 = project_vertex(Vertex { x: -0.14, y:  0.22, z: -0.05 }, rx, ry, scale, cx, cy);
        draw_glow_line(buf, p0.0, p0.1, p1.0, p1.1, 225.0, 240.0, 255.0, ring_in);
        draw_glow_line(buf, p1.0, p1.1, p2.0, p2.1, 225.0, 240.0, 255.0, ring_in);
        draw_glow_line(buf, p2.0, p2.1, p0.0, p0.1, 225.0, 240.0, 255.0, ring_in);
    }
}

/* ---- Procedural stereo startup chime (synced to the 3.20s animation) ---- */

/// Clean sine approximation for crystal-pure audio synthesis (`x` in radians).
#[inline]
fn sin_audio(mut x: f32) -> f32 {
    const PI: f32 = core::f32::consts::PI;
    const TWO_PI: f32 = 2.0 * PI;
    let k = (x / TWO_PI) as i32;
    x -= (k as f32) * TWO_PI;
    if x > PI { x -= TWO_PI; }
    if x < -PI { x += TWO_PI; }
    // Fold into [-PI/2, PI/2] for crisp accuracy (max error < 0.0002)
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
fn exp_neg(d: f32) -> f32 {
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
fn soft_limit(x: f32) -> f32 {
    let a = absf(x);
    if a < 0.65 {
        x
    } else {
        let sign = if x >= 0.0 { 1.0 } else { -1.0 };
        let over = a - 0.65;
        sign * (0.65 + over / (1.0 + over * 2.8))
    }
}

/// Single glassy bell note with soft attack, harmonic shimmer, and stereo pan.
#[inline]
fn bell_sample(t: f32, start: f32, freq: f32, amp: f32, decay: f32, pan: f32) -> (f32, f32) {
    let dt = t - start;
    if dt <= 0.0 || dt > 2.6 {
        return (0.0, 0.0);
    }
    const TWO_PI: f32 = 2.0 * core::f32::consts::PI;
    let atk = clamp01(dt / 0.012);
    let atk_s = atk * atk * (3.0 - 2.0 * atk);
    let env = atk_s * exp_neg(dt * decay);
    let env_over = atk_s * exp_neg(dt * decay * 2.7);
    let env_air = atk_s * exp_neg(dt * decay * 4.5);

    let ph = TWO_PI * freq * dt;
    // Slight bell detune on 2nd/3rd partials for a warm glassy PSP-like timbre
    let s = sin_audio(ph) * 0.72
          + sin_audio(ph * 2.002) * 0.20 * env_over
          + sin_audio(ph * 3.005) * 0.08 * env_air;
    let v = s * env * amp;
    // Constant-power-ish stereo pan (pan in [-1, 1])
    let gl = 0.7071 * (1.0 - pan * 0.55);
    let gr = 0.7071 * (1.0 + pan * 0.55);
    (v * gl, v * gr)
}

/// Warm ambient pad harmonic with slow stereo chorus movement.
#[inline]
fn pad_sample(t: f32, freq: f32, amp: f32, pan_rate: f32, phase_off: f32) -> (f32, f32) {
    const TWO_PI: f32 = 2.0 * core::f32::consts::PI;
    let ph_l = TWO_PI * (freq * 0.9985) * t + phase_off;
    let ph_r = TWO_PI * (freq * 1.0015) * t - phase_off;
    let l = sin_audio(ph_l) + 0.22 * sin_audio(ph_l * 2.0);
    let r = sin_audio(ph_r) + 0.22 * sin_audio(ph_r * 2.0);
    let sway = 0.18 * sin_audio(TWO_PI * pan_rate * t + phase_off);
    (l * amp * (1.0 - sway), r * amp * (1.0 + sway))
}

/// Synthesize an original PSP-inspired stereo ambient startup chime synced to
/// `umd_splash_render` (3.20s total: intro waves 0.0-0.65s, 3D ring 0.20-1.05s,
/// flare peak at 1.35s, wordmark reveal 0.85-1.75s, fade out 2.65-3.20s).
///
/// Writes `num_frames * 2` interleaved signed 16-bit PCM samples (L, R).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umd_splash_synth_audio(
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
    const TWO_PI: f32 = 2.0 * core::f32::consts::PI;

    // Gentle filtered-noise air whoosh state (stereo)
    let mut rng_l: u32 = 0x51A7_9C31;
    let mut rng_r: u32 = 0xA9E3_14B7;
    let mut lp1_l: f32 = 0.0;
    let mut lp2_l: f32 = 0.0;
    let mut lp1_r: f32 = 0.0;
    let mut lp2_r: f32 = 0.0;

    // Crystal arpeggio timed to the animation beats (Dmaj9 sparkle)
    // (start_sec, freq_hz, amp, decay_rate, pan)
    let bells: [(f32, f32, f32, f32, f32); 7] = [
        (0.55, 440.00, 0.12, 1.9, -0.45), // A4  - 3D ring entering
        (0.84, 554.37, 0.14, 1.8,  0.38), // C#5 - wordmark starts rising
        (1.03, 659.25, 0.15, 1.7, -0.25), // E5
        (1.20, 739.99, 0.16, 1.6,  0.22), // F#5
        (1.34, 880.00, 0.21, 1.4, -0.10), // A5  - flare peak (1.35s)
        (1.36, 1174.66, 0.11, 1.9, 0.28), // D6  - crystalline top sparkle
        (1.52, 659.25, 0.10, 1.3,  0.00), // E5  - soft resolving shimmer
    ];

    for i in 0..num_frames {
        let t = i as f32 / sr;

        // 1. Warm Dmaj9 ambient pad bed (swells with intro waves, dissolves cleanly)
        let pad_in = smoothstep(0.0, 0.85, t);
        let pad_out = 1.0 - smoothstep(1.95, dur - 0.08, t);
        let pad_env = pad_in * pad_out;

        let mut l = 0.0f32;
        let mut r = 0.0f32;

        if pad_env > 0.0005 {
            let p1 = pad_sample(t, 146.83, 0.12, 0.23, 0.0); // D3
            let p2 = pad_sample(t, 220.00, 0.09, 0.31, 1.1); // A3
            let p3 = pad_sample(t, 329.63, 0.06, 0.19, 2.2); // E4
            let p4 = pad_sample(t, 369.99, 0.05, 0.27, 3.4); // F#4
            l += (p1.0 + p2.0 + p3.0 + p4.0) * pad_env;
            r += (p1.1 + p2.1 + p3.1 + p4.1) * pad_env;
        }

        // 2. Soft sub-bass bloom anchored right on the 1.35s boot flare
        if t > 0.90 && t < dur {
            let dt = t - 0.90;
            let sub_env = smoothstep(0.90, 1.36, t) * exp_neg(maxf(t - 1.36, 0.0) * 1.45);
            let sub = sin_audio(TWO_PI * 73.42 * dt) * 0.15 * sub_env; // D2
            l += sub;
            r += sub;
        }

        // 3. Airy stereo sweep (matches XMB ribbon motion + boot flare)
        let whoosh_env = smoothstep(0.05, 1.30, t) * exp_neg(maxf(t - 1.30, 0.0) * 2.6);
        if whoosh_env > 0.001 {
            rng_l ^= rng_l << 13; rng_l ^= rng_l >> 17; rng_l ^= rng_l << 5;
            rng_r ^= rng_r << 13; rng_r ^= rng_r >> 17; rng_r ^= rng_r << 5;
            let nl = ((rng_l as i32) as f32) * (1.0 / 2147483648.0);
            let nr = ((rng_r as i32) as f32) * (1.0 / 2147483648.0);
            // Smooth 2-pole low-pass opening up as the flare peaks
            let cutoff = lerp(0.018, 0.095, smoothstep(0.0, 1.35, t) * (1.0 - 0.55 * smoothstep(1.35, 2.5, t)));
            lp1_l += cutoff * (nl - lp1_l);
            lp2_l += cutoff * (lp1_l - lp2_l);
            lp1_r += cutoff * (nr - lp1_r);
            lp2_r += cutoff * (lp1_r - lp2_r);
            let w_amp = 0.085 * whoosh_env;
            l += lp2_l * w_amp;
            r += lp2_r * w_amp;
        }

        // 4. Crystal bell chimes + subtle echo reflections for a wide halo tail
        for &(start, freq, amp, decay, pan) in &bells {
            let dry = bell_sample(t, start, freq, amp, decay, pan);
            let e1 = bell_sample(t, start + 0.16, freq, amp * 0.24, decay * 0.92, -pan * 0.8);
            let e2 = bell_sample(t, start + 0.31, freq, amp * 0.11, decay * 0.85,  pan * 0.6);
            l += dry.0 + e1.0 + e2.0;
            r += dry.1 + e1.1 + e2.1;
        }

        // 5. Master click-free fade-in (25 ms) & smooth fade-out (last 350 ms)
        let m_in = smoothstep(0.0, 0.025, t);
        let m_out = 1.0 - smoothstep(dur - 0.35, dur, t);
        let master = m_in * m_out * 0.92;

        let sl = soft_limit(l * master);
        let sr_out = soft_limit(r * master);
        out[i * 2] = (sl * 32767.0) as i16;
        out[i * 2 + 1] = (sr_out * 32767.0) as i16;
    }
}
