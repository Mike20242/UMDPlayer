package com.psprecomp.umdplayer;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.GridLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.util.Locale;

public class MainActivity extends Activity {
    private static final int REQ_OPEN_ISO = 1001;

    private static final int COL_BG       = Color.parseColor("#0D1017");
    private static final int COL_PANEL    = Color.parseColor("#161B26");
    private static final int COL_CARD     = Color.parseColor("#1E2534");
    private static final int COL_BORDER   = Color.parseColor("#3A4862");
    private static final int COL_ACCENT   = Color.parseColor("#3898FF");
    private static final int COL_TEXT     = Color.parseColor("#F2F5FC");
    private static final int COL_MUTED    = Color.parseColor("#9BA8C0");

    private FrameLayout root;
    private boolean discLoaded = false;
    private int activeTab = 0; // 0=Playlists, 1=Episodes, 2=Audio/Subs, 3=RCO Art
    private int selAudioIdx = 0;
    private int selSubIdx = -1; // -1 = Off
    private String lastError = null;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        root = new FrameLayout(this);
        root.setBackgroundColor(COL_BG);
        setContentView(root);
        UiUtil.hideSystemBars(this);
        renderImportScreen();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) UiUtil.hideSystemBars(this);
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        if (isFinishing()) {
            UmdNative.closeDisc();
        }
    }

    private int dp(float v) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v,
                getResources().getDisplayMetrics());
    }

    private GradientDrawable roundBg(int fill, int stroke, float radiusDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fill);
        gd.setCornerRadius(dp(radiusDp));
        if (stroke != 0) gd.setStroke(dp(1), stroke);
        return gd;
    }

    private void pickIso() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        startActivityForResult(intent, REQ_OPEN_ISO);
    }

    private String queryDisplayName(Uri uri) {
        try (Cursor c = getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME},
                null, null, null)) {
            if (c != null && c.moveToFirst()) return c.getString(0);
        } catch (Exception ignored) {}
        return uri.getLastPathSegment() != null ? uri.getLastPathSegment() : "UMD.iso";
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_OPEN_ISO || resultCode != RESULT_OK || data == null || data.getData() == null) {
            return;
        }
        Uri uri = data.getData();
        String name = queryDisplayName(uri);
        try {
            ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(uri, "r");
            if (pfd == null) {
                lastError = "Unable to open file descriptor for ISO.";
                renderImportScreen();
                return;
            }
            int fd = pfd.detachFd();
            String err = UmdNative.openDiscFd(fd, name);
            if (err != null) {
                lastError = err;
                discLoaded = false;
                renderImportScreen();
            } else {
                lastError = null;
                discLoaded = true;
                activeTab = 0;
                selAudioIdx = 0;
                selSubIdx = -1;
                renderMenuScreen();
            }
        } catch (Exception e) {
            lastError = "Error: " + e.getMessage();
            renderImportScreen();
        }
    }

    private void renderImportScreen() {
        root.removeAllViews();

        LinearLayout center = new LinearLayout(this);
        center.setOrientation(LinearLayout.VERTICAL);
        center.setGravity(Gravity.CENTER);
        center.setPadding(dp(24), dp(24), dp(24), dp(24));

        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setGravity(Gravity.CENTER_HORIZONTAL);
        card.setBackground(roundBg(COL_PANEL, COL_BORDER, 16));
        card.setPadding(dp(28), dp(36), dp(28), dp(32));

        ImageView icon = new ImageView(this);
        icon.setImageResource(R.drawable.ic_launcher);
        LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(dp(84), dp(84));
        ilp.bottomMargin = dp(18);
        card.addView(icon, ilp);

        TextView title = new TextView(this);
        title.setText("UMDPlayer");
        title.setTextColor(COL_TEXT);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 28);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        card.addView(title);

        TextView tag = new TextView(this);
        tag.setText("Experimental PSP UMD Video Player");
        tag.setTextColor(COL_ACCENT);
        tag.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        tlp.topMargin = dp(4);
        tlp.bottomMargin = dp(16);
        card.addView(tag, tlp);

        TextView desc = new TextView(this);
        desc.setText("Import a PSP UMD Video disc image (.iso) to browse its menus and watch with hardware H.264 video, ATRAC3+ audio, and PNG subtitles.");
        desc.setTextColor(COL_MUTED);
        desc.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        desc.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        dlp.bottomMargin = dp(24);
        card.addView(desc, dlp);

        Button openBtn = new Button(this);
        openBtn.setText("Open UMD Video ISO...");
        openBtn.setAllCaps(false);
        openBtn.setTextColor(Color.WHITE);
        openBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        openBtn.setTypeface(Typeface.DEFAULT_BOLD);
        openBtn.setBackground(roundBg(COL_ACCENT, 0, 12));
        openBtn.setPadding(dp(28), dp(14), dp(28), dp(14));
        openBtn.setOnClickListener(v -> pickIso());
        card.addView(openBtn, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        if (lastError != null) {
            TextView errTv = new TextView(this);
            errTv.setText(lastError);
            errTv.setTextColor(Color.parseColor("#FFB4B4"));
            errTv.setBackground(roundBg(Color.parseColor("#48181C"), Color.parseColor("#C84646"), 10));
            errTv.setPadding(dp(14), dp(10), dp(14), dp(10));
            errTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            LinearLayout.LayoutParams elp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            elp.topMargin = dp(16);
            card.addView(errTv, elp);
        }

        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        center.addView(card, clp);
        root.addView(center, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    }

    private String fmtTime(double sec) {
        if (sec < 0) sec = 0;
        int t = (int) sec;
        int h = t / 3600, m = (t % 3600) / 60, s = t % 60;
        if (h > 0) return String.format(Locale.US, "%d:%02d:%02d", h, m, s);
        return String.format(Locale.US, "%02d:%02d", m, s);
    }

    private String prettyPlName(String raw) {
        if (raw.equals("1_Blk")) return "Spacer (Black)";
        if (raw.equals("2_Pre")) return "Opening / Warning";
        if (raw.equals("3_Main")) return "Play Full Feature";
        if (raw.equals("4_tokuten")) return "Bonus Feature (特典)";
        if (raw.equals("5_Still")) return "Still Gallery";
        int ep = raw.indexOf("_Ep");
        if (ep >= 0) return "Episode " + raw.substring(ep + 3);
        int us = raw.indexOf('_');
        if (us >= 0 && us + 1 < raw.length()) return raw.substring(us + 1);
        return raw;
    }

    private String langLabel(String entry) {
        int colon = entry.indexOf(':');
        String code = (colon >= 0) ? entry.substring(colon + 1) : entry;
        switch (code) {
            case "ja": return "Japanese (JA)";
            case "en": return "English (EN)";
            case "fr": return "French (FR)";
            case "de": return "German (DE)";
            case "es": return "Spanish (ES)";
            default: return code.toUpperCase(Locale.US);
        }
    }

    private int subIdOf(String entry) {
        int colon = entry.indexOf(':');
        if (colon < 0) return -1;
        try { return Integer.parseInt(entry.substring(0, colon)); } catch (Exception e) { return -1; }
    }

    private void launchPlayback(int clipIdx, double startSec, String label) {
        String[] aud = UmdNative.getClipAudioTracks(clipIdx);
        String[] sub = UmdNative.getClipSubTracks(clipIdx);
        int audioSubId = -1;
        if (aud.length > 0) {
            int ai = Math.min(selAudioIdx, aud.length - 1);
            audioSubId = subIdOf(aud[ai]);
        }
        int subSubId = -1;
        if (selSubIdx >= 0 && selSubIdx < sub.length) {
            subSubId = subIdOf(sub[selSubIdx]);
        }
        Intent it = new Intent(this, PlayerActivity.class);
        it.putExtra("clipIdx", clipIdx);
        it.putExtra("startSec", startSec);
        it.putExtra("audioSubId", audioSubId);
        it.putExtra("subSubId", subSubId);
        it.putExtra("label", label);
        startActivity(it);
    }

    private void renderMenuScreen() {
        root.removeAllViews();

        // Background PIC1.PNG
        byte[] pic1 = UmdNative.getPic1Png();
        if (pic1 != null) {
            Bitmap bm = BitmapFactory.decodeByteArray(pic1, 0, pic1.length);
            if (bm != null) {
                ImageView bg = new ImageView(this);
                bg.setImageBitmap(bm);
                bg.setScaleType(ImageView.ScaleType.CENTER_CROP);
                bg.setAlpha(0.28f);
                root.addView(bg, new FrameLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
            }
        }

        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);

        // Header
        LinearLayout hdr = new LinearLayout(this);
        hdr.setOrientation(LinearLayout.HORIZONTAL);
        hdr.setGravity(Gravity.CENTER_VERTICAL);
        hdr.setBackgroundColor(Color.parseColor("#DD0E131D"));
        hdr.setPadding(dp(16), dp(14), dp(16), dp(14));

        byte[] icon0 = UmdNative.getIcon0Png();
        if (icon0 != null) {
            Bitmap bm = BitmapFactory.decodeByteArray(icon0, 0, icon0.length);
            if (bm != null) {
                ImageView iv = new ImageView(this);
                iv.setImageBitmap(bm);
                iv.setScaleType(ImageView.ScaleType.CENTER_CROP);
                LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(dp(92), dp(52));
                ilp.rightMargin = dp(12);
                hdr.addView(iv, ilp);
            }
        }

        LinearLayout metaCol = new LinearLayout(this);
        metaCol.setOrientation(LinearLayout.VERTICAL);
        TextView titleTv = new TextView(this);
        titleTv.setText(UmdNative.getTitle());
        titleTv.setTextColor(COL_TEXT);
        titleTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 19);
        titleTv.setTypeface(Typeface.DEFAULT_BOLD);
        metaCol.addView(titleTv);

        TextView subTv = new TextView(this);
        String rco = UmdNative.getRcoName();
        subTv.setText(String.format(Locale.US, "%s • Sys %s • %d playlists%s",
                UmdNative.getDiscId(), UmdNative.getSystemVer(), UmdNative.getPlaylistCount(),
                rco.isEmpty() ? "" : (" • " + rco)));
        subTv.setTextColor(COL_MUTED);
        subTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        metaCol.addView(subTv);
        hdr.addView(metaCol, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button openBtn = new Button(this);
        openBtn.setText("ISO");
        openBtn.setAllCaps(false);
        openBtn.setTextColor(COL_TEXT);
        openBtn.setBackground(roundBg(COL_CARD, COL_BORDER, 8));
        openBtn.setPadding(dp(14), dp(8), dp(14), dp(8));
        openBtn.setOnClickListener(v -> pickIso());
        hdr.addView(openBtn);
        page.addView(hdr);

        // Tabs bar
        LinearLayout tabs = new LinearLayout(this);
        tabs.setOrientation(LinearLayout.HORIZONTAL);
        tabs.setPadding(dp(12), dp(10), dp(12), dp(8));
        String[] tabNames = {"Playlists", "Episodes", "Setup", "RCO Art"};
        for (int i = 0; i < 4; i++) {
            final int ti = i;
            TextView tv = new TextView(this);
            tv.setText(tabNames[i]);
            tv.setGravity(Gravity.CENTER);
            tv.setTextColor(COL_TEXT);
            tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            tv.setTypeface(activeTab == i ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
            tv.setBackground(roundBg(activeTab == i ? COL_ACCENT : COL_PANEL,
                    activeTab == i ? COL_ACCENT : COL_BORDER, 8));
            tv.setPadding(dp(8), dp(9), dp(8), dp(9));
            LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i < 3) tlp.rightMargin = dp(8);
            tv.setOnClickListener(v -> {
                activeTab = ti;
                renderMenuScreen();
            });
            tabs.addView(tv, tlp);
        }
        page.addView(tabs);

        ScrollView sv = new ScrollView(this);
        LinearLayout body = new LinearLayout(this);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(dp(12), dp(4), dp(12), dp(24));

        if (activeTab == 0) {
            int n = UmdNative.getPlaylistCount();
            for (int i = 0; i < n; i++) {
                String raw = UmdNative.getPlaylistName(i);
                if (raw.contains("_Ep") || raw.equals("1_Blk")) continue;
                int ci = UmdNative.getPlaylistClipIndex(i);
                if (ci < 0) continue;
                double dur = UmdNative.getPlaylistDurationSec(i);
                if (dur < 0.5) dur = UmdNative.getClipDurationSec(ci);
                double start = UmdNative.getPlaylistStartSec(i);
                String disp = prettyPlName(raw);
                body.addView(makeRow(disp,
                        UmdNative.getClipName(ci) + ".MPS  •  " + fmtTime(dur),
                        "▶ Play", v -> launchPlayback(ci, start, disp)));
            }
        } else if (activeTab == 1) {
            int n = UmdNative.getPlaylistCount();
            for (int i = 0; i < n; i++) {
                String raw = UmdNative.getPlaylistName(i);
                if (!raw.contains("_Ep")) continue;
                int ci = UmdNative.getPlaylistClipIndex(i);
                if (ci < 0) continue;
                double start = UmdNative.getPlaylistStartSec(i);
                double dur = UmdNative.getPlaylistDurationSec(i);
                String disp = prettyPlName(raw);
                body.addView(makeRow(disp,
                        "Starts " + fmtTime(start) + "  •  Length " + fmtTime(dur),
                        "▶ Watch", v -> launchPlayback(ci, start, disp)));
            }
        } else if (activeTab == 2) {
            int mc = UmdNative.getMainClipIndex();
            String[] aud = UmdNative.getClipAudioTracks(mc);
            String[] sub = UmdNative.getClipSubTracks(mc);

            body.addView(makeSectionHeader("Audio Track (ATRAC3+)"));
            for (int i = 0; i < aud.length; i++) {
                final int ai = i;
                boolean sel = (selAudioIdx == i);
                body.addView(makeChoiceRow("Track " + (i + 1) + ": " + langLabel(aud[i]), sel, v -> {
                    selAudioIdx = ai;
                    renderMenuScreen();
                }));
            }

            body.addView(makeSectionHeader("Subtitle Track (PNG)"));
            body.addView(makeChoiceRow("Off", selSubIdx < 0, v -> {
                selSubIdx = -1;
                renderMenuScreen();
            }));
            for (int i = 0; i < sub.length; i++) {
                final int si = i;
                boolean sel = (selSubIdx == i);
                body.addView(makeChoiceRow("Sub " + (i + 1) + ": " + langLabel(sub[i]), sel, v -> {
                    selSubIdx = si;
                    renderMenuScreen();
                }));
            }
        } else {
            int rn = UmdNative.getRcoImageCount();
            body.addView(makeSectionHeader(UmdNative.getRcoName() + " (" + rn + " PNG textures)"));
            GridLayout grid = new GridLayout(this);
            grid.setColumnCount(2);
            for (int i = 0; i < rn; i++) {
                byte[] png = UmdNative.getRcoImagePng(i);
                LinearLayout tile = new LinearLayout(this);
                tile.setOrientation(LinearLayout.VERTICAL);
                tile.setGravity(Gravity.CENTER);
                tile.setBackground(roundBg(COL_CARD, COL_BORDER, 8));
                tile.setPadding(dp(8), dp(8), dp(8), dp(6));

                if (png != null) {
                    Bitmap bm = BitmapFactory.decodeByteArray(png, 0, png.length);
                    if (bm != null) {
                        ImageView iv = new ImageView(this);
                        iv.setImageBitmap(bm);
                        iv.setScaleType(ImageView.ScaleType.FIT_CENTER);
                        tile.addView(iv, new LinearLayout.LayoutParams(
                                ViewGroup.LayoutParams.MATCH_PARENT, dp(48)));
                    }
                }
                TextView lbl = new TextView(this);
                lbl.setText(UmdNative.getRcoImageName(i));
                lbl.setTextColor(COL_MUTED);
                lbl.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
                lbl.setGravity(Gravity.CENTER);
                tile.addView(lbl);

                GridLayout.LayoutParams glp = new GridLayout.LayoutParams();
                glp.width = 0;
                glp.columnSpec = GridLayout.spec(GridLayout.UNDEFINED, 1f);
                glp.setMargins(dp(4), dp(4), dp(4), dp(4));
                grid.addView(tile, glp);
            }
            body.addView(grid);
        }

        sv.addView(body);
        page.addView(sv, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        root.addView(page, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    }

    private View makeSectionHeader(String text) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextColor(COL_TEXT);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(12);
        lp.bottomMargin = dp(8);
        tv.setLayoutParams(lp);
        return tv;
    }

    private View makeRow(String title, String subtitle, String action, View.OnClickListener onClick) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setBackground(roundBg(COL_PANEL, COL_BORDER, 10));
        row.setPadding(dp(16), dp(14), dp(16), dp(14));
        row.setOnClickListener(onClick);

        LinearLayout left = new LinearLayout(this);
        left.setOrientation(LinearLayout.VERTICAL);
        TextView t = new TextView(this);
        t.setText(title);
        t.setTextColor(COL_TEXT);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        t.setTypeface(Typeface.DEFAULT_BOLD);
        left.addView(t);

        TextView s = new TextView(this);
        s.setText(subtitle);
        s.setTextColor(COL_MUTED);
        s.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        left.addView(s);
        row.addView(left, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        TextView act = new TextView(this);
        act.setText(action);
        act.setTextColor(COL_ACCENT);
        act.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        act.setTypeface(Typeface.DEFAULT_BOLD);
        row.addView(act);

        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(8);
        row.setLayoutParams(lp);
        return row;
    }

    private View makeChoiceRow(String label, boolean selected, View.OnClickListener onClick) {
        TextView tv = new TextView(this);
        tv.setText((selected ? "●  " : "○  ") + label);
        tv.setTextColor(COL_TEXT);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        tv.setTypeface(selected ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
        tv.setBackground(roundBg(selected ? COL_ACCENT : COL_PANEL,
                selected ? COL_ACCENT : COL_BORDER, 10));
        tv.setPadding(dp(16), dp(14), dp(16), dp(14));
        tv.setOnClickListener(onClick);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(8);
        tv.setLayoutParams(lp);
        return tv;
    }
}
