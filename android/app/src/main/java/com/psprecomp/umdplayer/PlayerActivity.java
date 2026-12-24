package com.psprecomp.umdplayer;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

public class PlayerActivity extends Activity implements SurfaceHolder.Callback {
    private static final String TAG = "UMDPlayer";

    private static final class Packet {
        final byte[] data;
        final int    len;
        final long   ptsUs;
        final long   extra; // video: isKey; audio: sampleRate; sub: durUs
        Packet(byte[] data, int len, long ptsUs, long extra) {
            this.data = data;
            this.len = len;
            this.ptsUs = ptsUs;
            this.extra = extra;
        }
    }

    private int clipIdx;
    private double startSec;
    private double endSec;
    private double clipDurationSec;
    private double viewDurationSec;
    private int audioSubId;
    private int subSubId;
    private String label;
    private boolean forceWidescreen;

    // Optional sequential playback queue ("Play Movie" on Home Screen)
    private int[] seqClipIdx = null;
    private double[] seqStartSec = null;
    private double[] seqEndSec = null;
    private String[] seqLabels = null;
    private boolean[] seqWidescreen = null;
    private int seqPos = 0;
    private int prefAudioIdx = 0;
    private int prefSubIdx = -1;
    private View audioSubSpacer;

    private static final class SubItem {
        final Bitmap bitmap;
        final long   startUs;
        final long   endUs;
        final int    subX;
        final int    subY;
        SubItem(Bitmap bitmap, long startUs, long endUs, int subX, int subY) {
            this.bitmap = bitmap;
            this.startUs = startUs;
            this.endUs = endUs;
            this.subX = subX;
            this.subY = subY;
        }
    }

    private int videoDispW = 0;
    private int videoDispH = 0;
    private final List<SubItem> subQueue = new ArrayList<>();
    private SubItem activeSub = null;
    private final AtomicBoolean eofReached = new AtomicBoolean(false);
    private final AtomicBoolean finishTriggered = new AtomicBoolean(false);

    private String[] audioTracks = new String[0];
    private String[] subTracks = new String[0];

    private SurfaceView surfaceView;
    private ImageView subView;
    private LinearLayout osdTop, osdBottom;
    private TextView timeTv, titleTv;
    private Button pauseBtn, audioBtn, subBtn;
    private SeekBar seekBar;

    private final Handler uiHandler = new Handler(Looper.getMainLooper());
    private ExecutorService subExecutor;

    // Multi-threaded pipeline:
    //   demuxThread -> videoQueue -> videoInThread -> MediaCodec -> videoOutThread -> Surface
    //               -> audioQueue -> audioThread   -> AudioTrack (master clock!)
    private final ArrayBlockingQueue<Packet> videoQueue = new ArrayBlockingQueue<>(96);
    private final ArrayBlockingQueue<Packet> audioQueue = new ArrayBlockingQueue<>(192);
    private final AtomicBoolean running = new AtomicBoolean(false);
    private final AtomicBoolean paused = new AtomicBoolean(false);
    private volatile boolean seekPending = false;
    private volatile double seekTargetSec = 0.0;
    private volatile boolean trackChangePending = false;
    private volatile int seekEpoch = 0;

    // Shared master audio clock (written by audioThread, read by videoOutThread)
    private volatile AudioTrack sharedAudioTrack = null;
    private volatile int sharedAudioSr = 48000;
    private volatile long audioAnchorUs = -1;
    private volatile long audioBaseHeadFrames = 0;
    private final AtomicLong audioSamplesWritten = new AtomicLong(0);

    private volatile double currentPtsSec = 0.0;
    private volatile MediaCodec activeCodec = null;
    private final Object codecLock = new Object();

    private Thread demuxThread, audioThread, videoInThread, videoOutThread;
    private boolean userDragging = false;
    private boolean osdVisible = false;
    private long lastActivityMs = 0;

    private int dp(float v) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v,
                getResources().getDisplayMetrics());
    }

    private GradientDrawable roundBg(int fill, float radiusDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fill);
        gd.setCornerRadius(dp(radiusDp));
        return gd;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        seqClipIdx      = getIntent().getIntArrayExtra("seqClipIdx");
        seqStartSec     = getIntent().getDoubleArrayExtra("seqStartSec");
        seqEndSec       = getIntent().getDoubleArrayExtra("seqEndSec");
        seqLabels       = getIntent().getStringArrayExtra("seqLabels");
        seqWidescreen   = getIntent().getBooleanArrayExtra("seqWidescreen");
        seqPos          = getIntent().getIntExtra("seqPos", 0);
        prefAudioIdx    = getIntent().getIntExtra("prefAudioIdx", 0);
        prefSubIdx      = getIntent().getIntExtra("prefSubIdx", -1);

        if (seqClipIdx != null && seqClipIdx.length > 0 && seqPos >= 0 && seqPos < seqClipIdx.length) {
            applyItemMeta(seqClipIdx[seqPos],
                    seqStartSec != null ? seqStartSec[seqPos] : 0.0,
                    seqEndSec != null ? seqEndSec[seqPos] : -1.0,
                    seqLabels != null ? seqLabels[seqPos] : "UMD Video",
                    seqWidescreen != null && seqWidescreen[seqPos],
                    true);
        } else {
            seqClipIdx = null;
            clipIdx    = getIntent().getIntExtra("clipIdx", 0);
            startSec   = getIntent().getDoubleExtra("startSec", 0.0);
            endSec     = getIntent().getDoubleExtra("endSec", -1.0);
            audioSubId = getIntent().getIntExtra("audioSubId", 0);
            subSubId   = getIntent().getIntExtra("subSubId", -1);
            label      = getIntent().getStringExtra("label");
            forceWidescreen = getIntent().getBooleanExtra("isWidescreen", false);
            if (label == null) label = "UMD Video";
            clipDurationSec = UmdNative.getClipDurationSec(clipIdx);
            if (endSec <= startSec + 0.5 || endSec > clipDurationSec + 1.0) {
                endSec = clipDurationSec;
            }
            viewDurationSec = Math.max(0.1, endSec - startSec);
            audioTracks = UmdNative.getClipAudioTracks(clipIdx);
            subTracks   = UmdNative.getClipSubTracks(clipIdx);
            currentPtsSec = startSec;
        }
        subExecutor = Executors.newSingleThreadExecutor();

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);

        surfaceView = new SurfaceView(this);
        FrameLayout.LayoutParams slp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT, Gravity.CENTER);
        root.addView(surfaceView, slp);
        surfaceView.getHolder().addCallback(this);

        subView = new ImageView(this);
        subView.setScaleType(ImageView.ScaleType.FIT_CENTER);
        FrameLayout.LayoutParams subLp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        subLp.bottomMargin = dp(20);
        root.addView(subView, subLp);

        // Top OSD
        osdTop = new LinearLayout(this);
        osdTop.setOrientation(LinearLayout.HORIZONTAL);
        osdTop.setGravity(Gravity.CENTER_VERTICAL);
        osdTop.setBackgroundColor(Color.parseColor("#B8080A10"));
        osdTop.setPadding(dp(14), dp(8), dp(14), dp(8));

        Button backBtn = new Button(this);
        backBtn.setText("← Menu");
        backBtn.setAllCaps(false);
        backBtn.setTextColor(Color.WHITE);
        backBtn.setBackground(roundBg(Color.parseColor("#33FFFFFF"), 8));
        backBtn.setOnClickListener(v -> finish());
        osdTop.addView(backBtn);

        titleTv = new TextView(this);
        titleTv.setText("  " + label);
        titleTv.setTextColor(Color.WHITE);
        titleTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        titleTv.setTypeface(Typeface.DEFAULT_BOLD);
        osdTop.addView(titleTv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        boolean showAudioBtn = audioTracks.length > 1;
        boolean showSubBtn = subTracks.length > 0;

        audioBtn = new Button(this);
        audioBtn.setAllCaps(false);
        audioBtn.setTextColor(Color.WHITE);
        audioBtn.setBackground(roundBg(Color.parseColor("#33FFFFFF"), 8));
        audioBtn.setOnClickListener(v -> cycleAudio());
        audioBtn.setVisibility(showAudioBtn ? View.VISIBLE : View.GONE);
        osdTop.addView(audioBtn);

        audioSubSpacer = new View(this);
        audioSubSpacer.setVisibility((showAudioBtn && showSubBtn) ? View.VISIBLE : View.GONE);
        osdTop.addView(audioSubSpacer, new LinearLayout.LayoutParams(dp(8), 1));

        subBtn = new Button(this);
        subBtn.setAllCaps(false);
        subBtn.setTextColor(Color.WHITE);
        subBtn.setBackground(roundBg(Color.parseColor("#33FFFFFF"), 8));
        subBtn.setOnClickListener(v -> cycleSub());
        subBtn.setVisibility(showSubBtn ? View.VISIBLE : View.GONE);
        osdTop.addView(subBtn);
        updateTrackButtons();

        root.addView(osdTop, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP));

        // Bottom OSD
        osdBottom = new LinearLayout(this);
        osdBottom.setOrientation(LinearLayout.VERTICAL);
        osdBottom.setBackgroundColor(Color.parseColor("#C8080A10"));
        osdBottom.setPadding(dp(16), dp(8), dp(16), dp(10));

        seekBar = new SeekBar(this);
        seekBar.setMax(1000);
        seekBar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                if (fromUser && viewDurationSec > 0) {
                    double rel = viewDurationSec * p / 1000.0;
                    timeTv.setText(fmtTime(rel) + " / " + fmtTime(viewDurationSec));
                }
            }
            @Override public void onStartTrackingTouch(SeekBar sb) { userDragging = true; bumpOsd(); }
            @Override public void onStopTrackingTouch(SeekBar sb) {
                userDragging = false;
                if (viewDurationSec > 0) {
                    seekTargetSec = startSec + (viewDurationSec * sb.getProgress() / 1000.0);
                    seekPending = true;
                }
                bumpOsd();
            }
        });
        osdBottom.addView(seekBar, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        LinearLayout ctrlRow = new LinearLayout(this);
        ctrlRow.setOrientation(LinearLayout.HORIZONTAL);
        ctrlRow.setGravity(Gravity.CENTER_VERTICAL);

        pauseBtn = new Button(this);
        pauseBtn.setText("❚❚ Pause");
        pauseBtn.setAllCaps(false);
        pauseBtn.setTextColor(Color.WHITE);
        pauseBtn.setBackground(roundBg(Color.parseColor("#3898FF"), 8));
        pauseBtn.setOnClickListener(v -> {
            paused.set(!paused.get());
            pauseBtn.setText(paused.get() ? "▶ Play" : "❚❚ Pause");
            AudioTrack at = sharedAudioTrack;
            if (at != null) {
                try {
                    if (paused.get()) at.pause();
                    else at.play();
                } catch (IllegalStateException ignored) {}
            }
            bumpOsd();
        });
        ctrlRow.addView(pauseBtn);

        Button back10 = new Button(this);
        back10.setText("-10s");
        back10.setAllCaps(false);
        back10.setTextColor(Color.WHITE);
        back10.setBackgroundColor(Color.TRANSPARENT);
        back10.setOnClickListener(v -> {
            seekTargetSec = Math.max(startSec, currentPtsSec - 10);
            seekPending = true;
            bumpOsd();
        });
        ctrlRow.addView(back10);

        Button fwd10 = new Button(this);
        fwd10.setText("+10s");
        fwd10.setAllCaps(false);
        fwd10.setTextColor(Color.WHITE);
        fwd10.setBackgroundColor(Color.TRANSPARENT);
        fwd10.setOnClickListener(v -> {
            seekTargetSec = Math.min(endSec, currentPtsSec + 10);
            seekPending = true;
            bumpOsd();
        });
        ctrlRow.addView(fwd10);

        timeTv = new TextView(this);
        timeTv.setTextColor(Color.WHITE);
        timeTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        timeTv.setGravity(Gravity.END);
        ctrlRow.addView(timeTv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        osdBottom.addView(ctrlRow);
        root.addView(osdBottom, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM));

        root.setOnClickListener(v -> {
            osdVisible = !osdVisible;
            applyOsdVisibility();
            if (osdVisible) lastActivityMs = System.currentTimeMillis();
            UiUtil.hideSystemBars(this);
        });

        setContentView(root);
        UiUtil.hideSystemBars(this);
        applyOsdVisibility();
        uiHandler.post(uiTick);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) UiUtil.hideSystemBars(this);
    }

    private void clearSubtitlesOnUi() {
        synchronized (subQueue) {
            subQueue.clear();
        }
        activeSub = null;
        subView.setImageBitmap(null);
    }

    private void updateSubtitleDisplay(long nowUs) {
        SubItem desired = null;
        synchronized (subQueue) {
            while (!subQueue.isEmpty() && subQueue.get(0).endUs <= nowUs) {
                subQueue.remove(0);
            }
            for (SubItem it : subQueue) {
                if (it.startUs <= nowUs && nowUs < it.endUs) {
                    desired = it;
                    break;
                }
            }
        }
        if (desired != activeSub) {
            activeSub = desired;
            if (desired != null) {
                layoutSubtitleView(desired);
                subView.setImageBitmap(desired.bitmap);
            } else {
                subView.setImageBitmap(null);
            }
        }
    }

    private final Runnable uiTick = new Runnable() {
        @Override public void run() {
            if (!userDragging && viewDurationSec > 0.1) {
                double rel = Math.max(0.0, Math.min(viewDurationSec, currentPtsSec - startSec));
                int p = (int) Math.max(0, Math.min(1000, (rel / viewDurationSec) * 1000.0));
                seekBar.setProgress(p);
                timeTv.setText(fmtTime(rel) + " / " + fmtTime(viewDurationSec));
            }
            if (osdVisible && !paused.get() && !userDragging &&
                    System.currentTimeMillis() - lastActivityMs > 3000) {
                osdVisible = false;
                applyOsdVisibility();
            }
            long masterUs = getMasterClockUs();
            long nowUs = (masterUs >= 0) ? masterUs : (long) (currentPtsSec * 1_000_000.0);
            updateSubtitleDisplay(nowUs);
            if (!isFinishing()) uiHandler.postDelayed(this, 40);
        }
    };

    private void layoutSubtitleView(SubItem item) {
        if (item == null || item.bitmap == null) return;
        Bitmap bm = item.bitmap;
        View parent = (View) surfaceView.getParent();
        int vw = videoDispW > 0 ? videoDispW : (parent != null ? parent.getWidth() : 0);
        int vh = videoDispH > 0 ? videoDispH : (parent != null ? parent.getHeight() : 0);
        if (vw <= 0 || vh <= 0) return;

        float sx = vw / 480.0f;
        float sy = vh / 272.0f;
        float scale = Math.min(sx, sy) * 0.78f;

        int sw = Math.max(1, Math.round(bm.getWidth() * scale));
        int sh = Math.max(1, Math.round(bm.getHeight() * scale));

        boolean isVertical = bm.getHeight() > bm.getWidth() * 1.6f;
        int maxW = Math.round(vw * (isVertical ? 0.25f : 0.82f));
        int maxH = Math.round(vh * (isVertical ? 0.60f : 0.18f));
        if (sw > maxW) {
            float r = (float) maxW / sw;
            sw = maxW;
            sh = Math.max(1, Math.round(sh * r));
        }
        if (sh > maxH) {
            float r = (float) maxH / sh;
            sh = maxH;
            sw = Math.max(1, Math.round(sw * r));
        }

        FrameLayout.LayoutParams lp;
        if (item.subY > 0 && item.subY < 130) {
            /* Top or vertical side subtitle placed in PSP 480x272 coords */
            int xPx = Math.round(item.subX * sx) + ((parent.getWidth() - vw) / 2);
            int yPx = Math.round(item.subY * sy) + ((parent.getHeight() - vh) / 2);
            if (xPx + sw > ((parent.getWidth() + vw) / 2)) xPx = ((parent.getWidth() + vw) / 2) - sw - dp(6);
            if (yPx + sh > ((parent.getHeight() + vh) / 2)) yPx = ((parent.getHeight() + vh) / 2) - sh - dp(6);
            lp = new FrameLayout.LayoutParams(sw, sh, Gravity.TOP | Gravity.START);
            lp.leftMargin = Math.max(0, xPx);
            lp.topMargin = Math.max(0, yPx);
        } else {
            /* Standard bottom horizontal subtitle centered inside the video picture */
            lp = new FrameLayout.LayoutParams(sw, sh, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
            lp.bottomMargin = Math.max(dp(10), Math.round(vh * 0.055f));
        }
        subView.setLayoutParams(lp);
    }

    private void applyItemMeta(int ci, double st, double en, String lbl, boolean wide, boolean resolvePrefs) {
        clipIdx = ci;
        startSec = st;
        label = (lbl != null) ? lbl : "UMD Video";
        forceWidescreen = wide;
        clipDurationSec = UmdNative.getClipDurationSec(clipIdx);
        if (en <= startSec + 0.5 || en > clipDurationSec + 1.0) {
            endSec = clipDurationSec;
        } else {
            endSec = en;
        }
        viewDurationSec = Math.max(0.1, endSec - startSec);
        audioTracks = UmdNative.getClipAudioTracks(clipIdx);
        subTracks = UmdNative.getClipSubTracks(clipIdx);
        if (resolvePrefs) {
            audioSubId = -1;
            if (audioTracks.length > 0) {
                int ai = Math.max(0, Math.min(prefAudioIdx, audioTracks.length - 1));
                audioSubId = subIdOf(audioTracks[ai]);
            }
            subSubId = -1;
            if (prefSubIdx >= 0 && prefSubIdx < subTracks.length) {
                subSubId = subIdOf(subTracks[prefSubIdx]);
            }
        }
        currentPtsSec = startSec;
    }

    private void advanceSequenceItem(int nextPos) {
        if (isFinishing() || seqClipIdx == null || nextPos < 0 || nextPos >= seqClipIdx.length) {
            if (!isFinishing()) finish();
            return;
        }
        stopPipeline();
        clearSubtitlesOnUi();
        seqPos = nextPos;
        applyItemMeta(seqClipIdx[seqPos],
                seqStartSec != null ? seqStartSec[seqPos] : 0.0,
                seqEndSec != null ? seqEndSec[seqPos] : -1.0,
                seqLabels != null ? seqLabels[seqPos] : "UMD Video",
                seqWidescreen != null && seqWidescreen[seqPos],
                true);
        Log.i(TAG, "Sequence advancing to [" + seqPos + "/" + seqClipIdx.length + "] " + label
                + " clip=" + clipIdx + " " + startSec + ".." + endSec);

        titleTv.setText("  " + label);
        boolean showAudioBtn = audioTracks.length > 1;
        boolean showSubBtn = subTracks.length > 0;
        audioBtn.setVisibility(showAudioBtn ? View.VISIBLE : View.GONE);
        subBtn.setVisibility(showSubBtn ? View.VISIBLE : View.GONE);
        if (audioSubSpacer != null) {
            audioSubSpacer.setVisibility((showAudioBtn && showSubBtn) ? View.VISIBLE : View.GONE);
        }
        updateTrackButtons();
        seekBar.setProgress(0);
        timeTv.setText(fmtTime(0) + " / " + fmtTime(viewDurationSec));

        Surface s = surfaceView.getHolder().getSurface();
        if (s != null && s.isValid()) {
            startPipeline(s);
        } else {
            finish();
        }
    }

    private void finishPlaybackOnce() {
        if (finishTriggered.compareAndSet(false, true)) {
            running.set(false);
            uiHandler.post(() -> {
                if (isFinishing()) return;
                if (seqClipIdx != null && seqPos + 1 < seqClipIdx.length) {
                    advanceSequenceItem(seqPos + 1);
                } else {
                    finish();
                }
            });
        }
    }

    private void bumpOsd() {
        osdVisible = true;
        lastActivityMs = System.currentTimeMillis();
        applyOsdVisibility();
    }

    private void applyOsdVisibility() {
        int vis = osdVisible ? View.VISIBLE : View.GONE;
        osdTop.setVisibility(vis);
        osdBottom.setVisibility(vis);
    }

    private int subIdOf(String entry) {
        int colon = entry.indexOf(':');
        if (colon < 0) return -1;
        try { return Integer.parseInt(entry.substring(0, colon)); } catch (Exception e) { return -1; }
    }

    private String langOf(String entry) {
        int colon = entry.indexOf(':');
        return (colon >= 0) ? entry.substring(colon + 1) : entry;
    }

    private boolean isHiddenSubTrack(int idx) {
        if (idx < 0 || idx >= subTracks.length) return false;
        String id = UmdNative.getDiscId();
        boolean isTj = (id != null && "NFPA-64829".equals(id.trim()));
        return isTj && idx == 0 && "ja".equals(langOf(subTracks[0]));
    }

    private void updateTrackButtons() {
        String aLbl = "Audio: —";
        for (String t : audioTracks) if (subIdOf(t) == audioSubId) aLbl = "Audio: " + langOf(t);
        String sLbl = "Sub: Off";
        for (int i = 0; i < subTracks.length; i++) {
            if (isHiddenSubTrack(i)) continue;
            String t = subTracks[i];
            if (subIdOf(t) == subSubId) {
                sLbl = "Sub: " + langOf(t);
                break;
            }
        }
        audioBtn.setText(aLbl);
        subBtn.setText(sLbl);
    }

    private void cycleAudio() {
        if (audioTracks.length <= 1) return;
        int cur = 0;
        for (int i = 0; i < audioTracks.length; i++) if (subIdOf(audioTracks[i]) == audioSubId) cur = i;
        audioSubId = subIdOf(audioTracks[(cur + 1) % audioTracks.length]);
        trackChangePending = true;
        updateTrackButtons();
        bumpOsd();
    }

    private void cycleSub() {
        if (subTracks.length == 0) return;
        int cur = -1;
        if (subSubId >= 0) {
            for (int i = 0; i < subTracks.length; i++) {
                if (subIdOf(subTracks[i]) == subSubId) { cur = i; break; }
            }
        }
        int next = -1;
        for (int i = cur + 1; i < subTracks.length; i++) {
            if (!isHiddenSubTrack(i)) { next = i; break; }
        }
        subSubId = (next >= 0) ? subIdOf(subTracks[next]) : -1;
        prefSubIdx = next;
        clearSubtitlesOnUi();
        trackChangePending = true;
        updateTrackButtons();
        bumpOsd();
    }

    private String fmtTime(double sec) {
        if (sec < 0) sec = 0;
        int t = (int) sec;
        int h = t / 3600, m = (t % 3600) / 60, s = t % 60;
        if (h > 0) return String.format(Locale.US, "%d:%02d:%02d", h, m, s);
        return String.format(Locale.US, "%02d:%02d", m, s);
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        startPipeline(holder.getSurface());
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        stopPipeline();
    }

    @Override
    protected void onPause() {
        super.onPause();
        paused.set(true);
        AudioTrack at = sharedAudioTrack;
        if (at != null) {
            try { at.pause(); } catch (IllegalStateException ignored) {}
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        uiHandler.removeCallbacks(uiTick);
        stopPipeline();
        if (subExecutor != null) subExecutor.shutdownNow();
    }

    private void adjustAspect(int videoW, int videoH) {
        adjustAspect(videoW, videoH, 0, 0);
    }

    private void adjustAspect(int videoW, int videoH, int sarNum, int sarDen) {
        if (videoW <= 0 || videoH <= 0) return;
        float dar;
        if (sarNum > 0 && sarDen > 0) {
            dar = ((float) videoW * sarNum) / ((float) videoH * sarDen);
        } else if (videoW == 720 && videoH == 480) {
            dar = forceWidescreen ? (16.0f / 9.0f) : (4.0f / 3.0f);
        } else {
            dar = (float) videoW / videoH;
        }
        View parent = (View) surfaceView.getParent();
        if (parent == null || parent.getWidth() <= 0 || parent.getHeight() <= 0) return;
        float pw = parent.getWidth(), ph = parent.getHeight();
        int tw, th;
        if (pw / ph > dar) { th = (int) ph; tw = (int) (ph * dar); }
        else { tw = (int) pw; th = (int) (pw / dar); }
        videoDispW = tw;
        videoDispH = th;
        surfaceView.setLayoutParams(new FrameLayout.LayoutParams(tw, th, Gravity.CENTER));
        if (activeSub != null) layoutSubtitleView(activeSub);
    }

    private void startPipeline(Surface surface) {
        stopPipeline();
        if (!UmdNative.openStream(clipIdx, audioSubId, subSubId, startSec)) {
            Log.e(TAG, "openStream failed");
            return;
        }

        try {
            MediaFormat fmt = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, 720, 480);
            fmt.setInteger(MediaFormat.KEY_PRIORITY, 0);        // realtime priority
            fmt.setInteger(MediaFormat.KEY_OPERATING_RATE, 60);   // keep HW decoder clocked up
            MediaCodec codec = MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_VIDEO_AVC);
            codec.configure(fmt, surface, null, 0);
            codec.start();
            synchronized (codecLock) {
                activeCodec = codec;
            }
        } catch (Throwable t) {
            Log.e(TAG, "MediaCodec init failed", t);
            UmdNative.closeStream();
            return;
        }

        videoQueue.clear();
        audioQueue.clear();
        audioAnchorUs = -1;
        audioBaseHeadFrames = 0;
        audioSamplesWritten.set(0);
        eofReached.set(false);
        finishTriggered.set(false);
        running.set(true);
        paused.set(false);

        demuxThread    = new Thread(this::demuxLoop,    "UMDDemux");
        audioThread    = new Thread(this::audioLoop,    "UMDAudio");
        videoInThread  = new Thread(this::videoInLoop,  "UMDVideoIn");
        videoOutThread = new Thread(this::videoOutLoop, "UMDVideoOut");

        demuxThread.setPriority(Thread.NORM_PRIORITY + 1);
        audioThread.setPriority(Thread.MAX_PRIORITY - 1);
        videoOutThread.setPriority(Thread.NORM_PRIORITY + 2);

        demuxThread.start();
        audioThread.start();
        videoInThread.start();
        videoOutThread.start();
    }

    private void stopPipeline() {
        running.set(false);
        videoQueue.clear();
        audioQueue.clear();

        Thread[] ts = { demuxThread, videoInThread, videoOutThread, audioThread };
        for (Thread t : ts) {
            if (t != null) t.interrupt();
        }
        for (Thread t : ts) {
            if (t != null) {
                try { t.join(800); } catch (InterruptedException ignored) {}
            }
        }
        demuxThread = videoInThread = videoOutThread = audioThread = null;

        synchronized (codecLock) {
            if (activeCodec != null) {
                try { activeCodec.stop(); activeCodec.release(); } catch (Throwable ignored) {}
                activeCodec = null;
            }
        }
        if (sharedAudioTrack != null) {
            try { sharedAudioTrack.stop(); sharedAudioTrack.release(); } catch (Throwable ignored) {}
            sharedAudioTrack = null;
        }
        UmdNative.closeStream();
    }

    /** Master clock in microseconds using hardware AudioTrack playback head when active. */
    private long getMasterClockUs() {
        AudioTrack at = sharedAudioTrack;
        long anchor = audioAnchorUs;
        if (at != null && anchor >= 0) {
            long head = at.getPlaybackHeadPosition() & 0xFFFFFFFFL;
            long playedFrames = head - audioBaseHeadFrames;
            if (playedFrames < 0) playedFrames = 0;
            return anchor + (playedFrames * 1_000_000L) / sharedAudioSr;
        }
        return -1;
    }

    private void demuxLoop() {
        ByteBuffer directBuf = ByteBuffer.allocateDirect(512 * 1024);
        long[] meta = new long[5];

        while (running.get()) {
            try {
                if (seekPending) {
                    seekPending = false;
                    double target = seekTargetSec;
                    double landed = UmdNative.seekStream(target);
                    seekEpoch++;
                    videoQueue.clear();
                    audioQueue.clear();
                    synchronized (codecLock) {
                        if (activeCodec != null) {
                            try { activeCodec.flush(); } catch (IllegalStateException ignored) {}
                        }
                    }
                    AudioTrack at = sharedAudioTrack;
                    if (at != null) {
                        try {
                            at.pause();
                            at.flush();
                            if (!paused.get()) at.play();
                        } catch (IllegalStateException ignored) {}
                    }
                    audioAnchorUs = -1;
                    audioSamplesWritten.set(0);
                    currentPtsSec = landed;
                    uiHandler.post(this::clearSubtitlesOnUi);
                    continue;
                }

                if (trackChangePending) {
                    trackChangePending = false;
                    UmdNative.setTracks(audioSubId, subSubId);
                    audioQueue.clear();
                    AudioTrack at = sharedAudioTrack;
                    if (at != null) {
                        try {
                            at.pause();
                            at.flush();
                            if (!paused.get()) at.play();
                        } catch (IllegalStateException ignored) {}
                    }
                    audioAnchorUs = -1;
                    audioSamplesWritten.set(0);
                    continue;
                }

                // Backpressure only when BOTH queues are comfortable, or sleep lightly
                if (videoQueue.remainingCapacity() == 0 && audioQueue.remainingCapacity() == 0) {
                    Thread.sleep(8);
                    continue;
                }

                int n = UmdNative.nextPacketDirect(directBuf, meta);
                if (n < 0) {
                    // Direct buffer too small for a huge IDR AU: grow once and retry
                    int need = -n + 65536;
                    directBuf = ByteBuffer.allocateDirect(Math.max(need, directBuf.capacity() * 2));
                    continue;
                }
                int type = (int) meta[0];
                if (type == 0) {
                    eofReached.set(true);
                    break;
                }
                if (n == 0) continue;

                byte[] copy = new byte[n];
                directBuf.position(0);
                directBuf.get(copy, 0, n);

                if (type == 1) {
                    Packet p = new Packet(copy, n, meta[1], meta[2]);
                    while (running.get() && !seekPending && !trackChangePending) {
                        if (videoQueue.offer(p, 15, TimeUnit.MILLISECONDS)) break;
                    }
                } else if (type == 2) {
                    Packet p = new Packet(copy, n, meta[1], meta[3]);
                    while (running.get() && !seekPending && !trackChangePending) {
                        if (audioQueue.offer(p, 15, TimeUnit.MILLISECONDS)) break;
                    }
                } else if (type == 3) {
                    final long sStart = meta[1];
                    final long sEnd = meta[1] + meta[2];
                    final int sX = (int) meta[3];
                    final int sY = (int) meta[4];
                    final int epoch = seekEpoch;
                    final byte[] png = copy;
                    subExecutor.execute(() -> {
                        if (epoch != seekEpoch) return;
                        Bitmap bm = BitmapFactory.decodeByteArray(png, 0, png.length);
                        if (bm != null) {
                            synchronized (subQueue) {
                                subQueue.add(new SubItem(bm, sStart, sEnd, sX, sY));
                                subQueue.sort(Comparator.comparingLong(it -> it.startUs));
                            }
                            Log.i(TAG, String.format(Locale.US,
                                    "SUB decoded %dx%d at (%d,%d) [%.2fs -> %.2fs]",
                                    bm.getWidth(), bm.getHeight(), sX, sY, sStart / 1e6, sEnd / 1e6));
                        } else {
                            Log.w(TAG, "SUB PNG decode failed (" + png.length + " bytes)");
                        }
                    });
                }
            } catch (InterruptedException ie) {
                if (!running.get()) break;
            } catch (Throwable t) {
                Log.e(TAG, "demux error", t);
            }
        }
    }

    private void audioLoop() {
        while (running.get()) {
            try {
                if (paused.get()) {
                    Thread.sleep(15);
                    continue;
                }
                Packet p = audioQueue.poll(20, TimeUnit.MILLISECONDS);
                if (p == null) continue;

                int sr = (p.extra > 0) ? (int) p.extra : 48000;
                AudioTrack at = sharedAudioTrack;
                if (at == null || sharedAudioSr != sr) {
                    if (at != null) {
                        try { at.stop(); at.release(); } catch (Throwable ignored) {}
                    }
                    sharedAudioSr = sr;
                    int minBuf = AudioTrack.getMinBufferSize(sr,
                            AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT);
                    int bufSize = Math.max(minBuf * 3, (sr / 5) * 4); // ~200 ms buffer
                    at = new AudioTrack.Builder()
                            .setAudioAttributes(new AudioAttributes.Builder()
                                    .setUsage(AudioAttributes.USAGE_MEDIA)
                                    .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE).build())
                            .setAudioFormat(new AudioFormat.Builder()
                                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                                    .setSampleRate(sr)
                                    .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).build())
                            .setBufferSizeInBytes(bufSize)
                            .setTransferMode(AudioTrack.MODE_STREAM)
                            .build();
                    at.play();
                    sharedAudioTrack = at;
                    audioAnchorUs = -1;
                }

                if (audioAnchorUs < 0) {
                    audioBaseHeadFrames = at.getPlaybackHeadPosition() & 0xFFFFFFFFL;
                    audioAnchorUs = p.ptsUs;
                }

                int written = 0;
                while (written < p.len && running.get() && !paused.get() && !seekPending) {
                    int w = at.write(p.data, written, p.len - written, AudioTrack.WRITE_BLOCKING);
                    if (w <= 0) break;
                    written += w;
                }
                audioSamplesWritten.addAndGet(written / 4);
            } catch (InterruptedException ie) {
                if (!running.get()) break;
            } catch (Throwable t) {
                Log.e(TAG, "audio error", t);
            }
        }
    }

    private void videoInLoop() {
        while (running.get()) {
            try {
                if (paused.get()) {
                    Thread.sleep(15);
                    continue;
                }
                Packet p = videoQueue.poll(15, TimeUnit.MILLISECONDS);
                if (p == null) continue;

                MediaCodec codec;
                synchronized (codecLock) { codec = activeCodec; }
                if (codec == null) continue;

                int inIdx = -1;
                while (running.get() && !seekPending && inIdx < 0) {
                    try {
                        inIdx = codec.dequeueInputBuffer(10000);
                    } catch (IllegalStateException ise) {
                        break;
                    }
                }
                if (inIdx < 0 || seekPending) continue;

                ByteBuffer ib = codec.getInputBuffer(inIdx);
                if (ib == null) continue;
                ib.clear();
                int toCopy = Math.min(p.len, ib.remaining());
                ib.put(p.data, 0, toCopy);
                int flags = (p.extra != 0) ? MediaCodec.BUFFER_FLAG_KEY_FRAME : 0;
                try {
                    codec.queueInputBuffer(inIdx, 0, toCopy, p.ptsUs, flags);
                } catch (IllegalStateException ignored) {}
            } catch (InterruptedException ie) {
                if (!running.get()) break;
            } catch (Throwable t) {
                Log.e(TAG, "videoIn error", t);
            }
        }
    }

    private void videoOutLoop() {
        MediaCodec.BufferInfo bi = new MediaCodec.BufferInfo();
        long wallStartNs = 0;
        long ptsBaseUs = -1;
        long startWaitMs = System.currentTimeMillis();
        int lastEpoch = seekEpoch;
        long lastLogMs = 0;
        int rendered = 0, dropped = 0;
        int pendingOutIdx = -1;
        long pendingPtsUs = 0;

        while (running.get()) {
            try {
                if (paused.get()) {
                    wallStartNs = 0;
                    Thread.sleep(15);
                    continue;
                }
                if (lastEpoch != seekEpoch) {
                    lastEpoch = seekEpoch;
                    wallStartNs = 0;
                    ptsBaseUs = -1;
                    startWaitMs = System.currentTimeMillis();
                    pendingOutIdx = -1;
                }

                MediaCodec codec;
                synchronized (codecLock) { codec = activeCodec; }
                if (codec == null) { Thread.sleep(10); continue; }

                int outIdx;
                long ptsUs;
                if (pendingOutIdx >= 0) {
                    outIdx = pendingOutIdx;
                    ptsUs = pendingPtsUs;
                    pendingOutIdx = -1;
                } else {
                    try {
                        outIdx = codec.dequeueOutputBuffer(bi, 10000);
                    } catch (IllegalStateException ise) {
                        Thread.sleep(10);
                        continue;
                    }
                    if (outIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                        MediaFormat of = codec.getOutputFormat();
                        int w = of.getInteger(MediaFormat.KEY_WIDTH);
                        int h = of.getInteger(MediaFormat.KEY_HEIGHT);
                        int sn = 0, sd = 0;
                        try {
                            if (of.containsKey("sar-width") && of.containsKey("sar-height")) {
                                sn = of.getInteger("sar-width");
                                sd = of.getInteger("sar-height");
                            }
                        } catch (Throwable ignored) {}
                        final int fsn = sn, fsd = sd;
                        uiHandler.post(() -> adjustAspect(w, h, fsn, fsd));
                        continue;
                    }
                    if (outIdx < 0) {
                        if (eofReached.get() && videoQueue.isEmpty()) {
                            finishPlaybackOnce();
                            break;
                        }
                        continue;
                    }
                    ptsUs = bi.presentationTimeUs;
                }

                long masterUs = getMasterClockUs();
                // Wait briefly for AudioTrack clock to start so video never blasts ahead at t=0
                if (masterUs < 0 && System.currentTimeMillis() - startWaitMs < 600) {
                    pendingOutIdx = outIdx;
                    pendingPtsUs = ptsUs;
                    Thread.sleep(8);
                    continue;
                }

                long nowNs = System.nanoTime();
                long diffUs;
                if (masterUs >= 0) {
                    diffUs = ptsUs - masterUs;
                    // Only treat extreme discontinuities (>15s) as a clock reset
                    if (Math.abs(diffUs) > 15_000_000L) {
                        diffUs = 0;
                    }
                } else {
                    if (ptsBaseUs < 0 || wallStartNs == 0) {
                        ptsBaseUs = ptsUs;
                        wallStartNs = nowNs;
                    }
                    long targetNs = wallStartNs + (ptsUs - ptsBaseUs) * 1000L;
                    diffUs = (targetNs - nowNs) / 1000L;
                }

                // If video is ahead of audio by >120ms, hold this frame without dropping or blasting!
                if (diffUs > 120_000L) {
                    pendingOutIdx = outIdx;
                    pendingPtsUs = ptsUs;
                    long sleepMs = Math.min(30L, (diffUs - 60_000L) / 1000L);
                    Thread.sleep(Math.max(4L, sleepMs));
                    continue;
                }

                currentPtsSec = Math.max(0.0, ptsUs / 1_000_000.0);
                // Stop individually at the episode/playlist end and auto-return to menu
                if (endSec > startSec + 1.0 && currentPtsSec >= endSec - 0.08) {
                    try { codec.releaseOutputBuffer(outIdx, true); } catch (IllegalStateException ignored) {}
                    finishPlaybackOnce();
                    break;
                }
                try {
                    if (diffUs < -80_000L) {
                        dropped++;
                        codec.releaseOutputBuffer(outIdx, false);
                    } else if (diffUs > 8_000L) {
                        rendered++;
                        codec.releaseOutputBuffer(outIdx, nowNs + diffUs * 1000L);
                    } else {
                        rendered++;
                        codec.releaseOutputBuffer(outIdx, true);
                    }
                } catch (IllegalStateException ignored) {}

                long nowMs = System.currentTimeMillis();
                if (nowMs - lastLogMs >= 2000) {
                    lastLogMs = nowMs;
                    Log.i(TAG, String.format(Locale.US,
                            "AVSYNC v=%.2fs a=%.2fs diff=%+.1fms ren=%d drop=%d qV=%d qA=%d",
                            ptsUs / 1e6, masterUs >= 0 ? masterUs / 1e6 : -1.0,
                            diffUs / 1000.0, rendered, dropped,
                            videoQueue.size(), audioQueue.size()));
                    rendered = 0;
                    dropped = 0;
                }
            } catch (InterruptedException ie) {
                if (!running.get()) break;
            } catch (Throwable t) {
                Log.e(TAG, "videoOut error", t);
            }
        }
    }
}
