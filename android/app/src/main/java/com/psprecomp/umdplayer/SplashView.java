package com.psprecomp.umdplayer;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.os.SystemClock;
import android.util.TypedValue;
import android.view.MotionEvent;
import android.view.View;

/**
 * Full-screen PSP-inspired startup animation view powered by the pure-Rust
 * renderer ({@code umd_splash.rs}) via {@link UmdNative#renderSplashFrame}.
 * Plays once per cold launch (~3.2s) and supports tap-to-skip.
 */
public final class SplashView extends View {
    private static final int FRAME_W = 480;
    private static final int FRAME_H = 272;
    private static final float HOLD_END_SEC = 2.65f;
    private static final float TOTAL_SEC = 3.20f;
    private static final float SKIP_FADE_SEC = 0.22f;
    private static final int AUDIO_SAMPLE_RATE = 48000;
    private static final int AUDIO_FRAMES = (int) (AUDIO_SAMPLE_RATE * TOTAL_SEC);

    private final Runnable onFinished;
    private final Bitmap frame;
    private final Object audioLock = new Object();
    private AudioTrack splashAudio = null;
    private volatile boolean audioCancelled = false;
    private boolean audioStarted = false;
    private final Paint bmpPaint = new Paint(Paint.FILTER_BITMAP_FLAG);
    private final Paint bgPaint = new Paint();
    private final Paint titlePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint subPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Rect srcRect = new Rect(0, 0, FRAME_W, FRAME_H);
    private final RectF dstRect = new RectF();

    private long startMs = -1L;
    private long skipStartMs = -1L;
    private float skipStartAlpha = 1f;
    private boolean finished = false;
    private boolean nativeFailed = false;

    public SplashView(Context context, Runnable onFinished) {
        super(context);
        this.onFinished = onFinished;
        this.frame = Bitmap.createBitmap(FRAME_W, FRAME_H, Bitmap.Config.ARGB_8888);

        bgPaint.setColor(Color.rgb(5, 9, 22));

        titlePaint.setColor(Color.WHITE);
        titlePaint.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD));
        titlePaint.setTextAlign(Paint.Align.CENTER);
        titlePaint.setTextSize(sp(42));
        titlePaint.setLetterSpacing(0.08f);
        titlePaint.setShadowLayer(dp(14), 0, dp(2), Color.argb(190, 60, 145, 255));

        subPaint.setColor(Color.rgb(196, 222, 255));
        subPaint.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.NORMAL));
        subPaint.setTextAlign(Paint.Align.CENTER);
        subPaint.setTextSize(sp(13));
        subPaint.setLetterSpacing(0.24f);
        subPaint.setShadowLayer(dp(8), 0, 0, Color.argb(160, 0, 0, 0));

        setClickable(true);
        setFocusable(true);
    }

    private float dp(float v) {
        return TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v,
                getResources().getDisplayMetrics());
    }

    private float sp(float v) {
        return TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, v,
                getResources().getDisplayMetrics());
    }

    private static float clamp01(float v) {
        return v < 0f ? 0f : (v > 1f ? 1f : v);
    }

    private static float smoothstep(float e0, float e1, float x) {
        float t = clamp01((x - e0) / (e1 - e0));
        return t * t * (3f - 2f * t);
    }

    public void skip() {
        if (finished || skipStartMs >= 0L) return;
        skipStartMs = SystemClock.uptimeMillis();
        skipStartAlpha = getAlpha();
        postInvalidateOnAnimation();
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        if (event.getActionMasked() == MotionEvent.ACTION_DOWN) {
            skip();
        }
        return true;
    }

    private void startAudioAsync() {
        if (audioStarted) return;
        audioStarted = true;
        new Thread(() -> {
            short[] pcm;
            try {
                pcm = UmdNative.synthSplashAudio(AUDIO_FRAMES, AUDIO_SAMPLE_RATE);
            } catch (Throwable ignored) {
                return;
            }
            if (pcm == null || pcm.length == 0 || audioCancelled) return;

            AudioTrack track = null;
            try {
                int byteSize = pcm.length * 2;
                track = new AudioTrack.Builder()
                        .setAudioAttributes(new AudioAttributes.Builder()
                                .setUsage(AudioAttributes.USAGE_MEDIA)
                                .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                                .build())
                        .setAudioFormat(new AudioFormat.Builder()
                                .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                                .setSampleRate(AUDIO_SAMPLE_RATE)
                                .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                                .build())
                        .setBufferSizeInBytes(byteSize)
                        .setTransferMode(AudioTrack.MODE_STATIC)
                        .build();

                int written = track.write(pcm, 0, pcm.length);
                if (written <= 0 || audioCancelled) {
                    track.release();
                    return;
                }

                synchronized (audioLock) {
                    if (audioCancelled) {
                        track.release();
                        return;
                    }
                    splashAudio = track;
                    track.play();
                }
            } catch (Throwable ignored) {
                if (track != null) {
                    try { track.release(); } catch (Throwable ignored2) {}
                }
            }
        }, "UMDSplashAudio").start();
    }

    private void setAudioVolume(float vol) {
        synchronized (audioLock) {
            if (splashAudio != null) {
                try { splashAudio.setVolume(clamp01(vol)); } catch (Throwable ignored) {}
            }
        }
    }

    private void stopAndReleaseAudio() {
        audioCancelled = true;
        AudioTrack toRelease;
        synchronized (audioLock) {
            toRelease = splashAudio;
            splashAudio = null;
        }
        if (toRelease != null) {
            try { toRelease.stop(); } catch (Throwable ignored) {}
            try { toRelease.release(); } catch (Throwable ignored) {}
        }
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        startAudioAsync();
    }

    private void finishOnce() {
        if (finished) return;
        finished = true;
        stopAndReleaseAudio();
        if (onFinished != null) {
            post(onFinished);
        }
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if (finished) return;

        long now = SystemClock.uptimeMillis();
        if (startMs < 0L) startMs = now;
        float t = (now - startMs) / 1000f;

        if (skipStartMs >= 0L) {
            float st = (now - skipStartMs) / 1000f;
            float a = skipStartAlpha * (1f - clamp01(st / SKIP_FADE_SEC));
            setAlpha(a);
            setAudioVolume(a);
            if (st >= SKIP_FADE_SEC) {
                finishOnce();
                return;
            }
        } else if (t >= TOTAL_SEC) {
            setAlpha(0f);
            finishOnce();
            return;
        } else if (t > HOLD_END_SEC) {
            float fade = 1f - smoothstep(HOLD_END_SEC, TOTAL_SEC, t);
            setAlpha(fade);
        } else {
            setAlpha(1f);
        }

        int w = getWidth();
        int h = getHeight();
        if (w <= 0 || h <= 0) {
            postInvalidateOnAnimation();
            return;
        }

        // Fill edge-to-edge while preserving PSP 480x272 aspect ratio (center-crop)
        float srcAspect = (float) FRAME_W / (float) FRAME_H;
        float dstAspect = (float) w / (float) h;
        if (dstAspect > srcAspect) {
            float drawH = w / srcAspect;
            float top = (h - drawH) * 0.5f;
            dstRect.set(0f, top, w, top + drawH);
        } else {
            float drawW = h * srcAspect;
            float left = (w - drawW) * 0.5f;
            dstRect.set(left, 0f, left + drawW, h);
        }

        if (!nativeFailed && !frame.isRecycled()) {
            try {
                UmdNative.renderSplashFrame(frame, t);
                canvas.drawBitmap(frame, srcRect, dstRect, bmpPaint);
            } catch (Throwable ignored) {
                nativeFailed = true;
                canvas.drawRect(0, 0, w, h, bgPaint);
            }
        } else {
            canvas.drawRect(0, 0, w, h, bgPaint);
        }

        // Crisp overlaid wordmark sliding gently into place under the 3D UMD ring
        float textIn = smoothstep(0.85f, 1.50f, t);
        if (textIn > 0.005f) {
            float rise = (1f - textIn) * dp(16);
            titlePaint.setAlpha((int) (255f * textIn));
            canvas.drawText("UMDPlayer", w * 0.5f, h * 0.72f + rise, titlePaint);

            float subIn = smoothstep(1.10f, 1.75f, t);
            if (subIn > 0.005f) {
                subPaint.setAlpha((int) (235f * subIn));
                canvas.drawText("PSP UMD VIDEO", w * 0.5f, h * 0.80f + rise * 0.6f, subPaint);
            }
        }

        postInvalidateOnAnimation();
    }

    @Override
    protected void onDetachedFromWindow() {
        super.onDetachedFromWindow();
        stopAndReleaseAudio();
        if (!frame.isRecycled()) {
            frame.recycle();
        }
    }
}
