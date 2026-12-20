package com.psprecomp.umdplayer;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.provider.Settings;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.GridLayout;
import android.widget.HorizontalScrollView;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;

public class MainActivity extends Activity {
    private static final int REQ_OPEN_ISO = 1001;
    private static final int REQ_STORAGE_PERM = 1002;
    private static final String PREFS_NAME = "umdplayer_prefs";
    private static final String KEY_LAST_DIR = "last_disc_dir";
    private static final String WRONG_ISO_MSG = "Hey! That's not the correct ISO! Try again!";

    // Modern dark cinema palette
    private static final int COL_BG_TOP    = Color.parseColor("#0B0F18");
    private static final int COL_BG_BOT    = Color.parseColor("#131C2E");
    private static final int COL_GLASS     = Color.parseColor("#CC141B29");
    private static final int COL_CARD      = Color.parseColor("#E61C2537");
    private static final int COL_BORDER    = Color.parseColor("#33FFFFFF");
    private static final int COL_BORDER_HI = Color.parseColor("#6656A6FF");
    private static final int COL_ACCENT    = Color.parseColor("#3B8BFF");
    private static final int COL_ACCENT_2  = Color.parseColor("#1F6FEB");
    private static final int COL_DISABLED  = Color.parseColor("#2A3242");
    private static final int COL_TEXT      = Color.parseColor("#F5F7FC");
    private static final int COL_MUTED     = Color.parseColor("#9BAAC4");
    private static final int COL_TEXT_DIS  = Color.parseColor("#657188");

    private static final class DiscEntry {
        final String catalogId;
        final String dirPath;
        DiscEntry(String catalogId, String dirPath) {
            this.catalogId = catalogId;
            this.dirPath = dirPath;
        }
    }

    private FrameLayout root;
    private final Handler uiHandler = new Handler(Looper.getMainLooper());
    private final List<DiscEntry> library = new ArrayList<>();
    private String selectedDir = null;
    private boolean discLoaded = false;
    private boolean inDiscMenu = false;
    private int activeTab = 0; // 0=Playlists, 1=Episodes, 2=Setup, 3=RCO Art
    private int selAudioIdx = 0;
    private int selSubIdx = -1;
    private final AtomicBoolean extracting = new AtomicBoolean(false);
    private final AtomicBoolean cancelExtract = new AtomicBoolean(false);

    private boolean permDialogShown = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        root = new FrameLayout(this);
        root.setBackgroundColor(COL_BG_TOP);
        setContentView(root);
        UiUtil.hideSystemBars(this);

        if (hasStorageAccess()) {
            scanLibraryAndAutoLoad();
        }
        renderHomeScreen();
        if (!hasStorageAccess()) {
            promptStorageAccess();
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (!extracting.get() && !inDiscMenu && hasStorageAccess()) {
            boolean wasLoaded = discLoaded;
            int prevCount = library.size();
            scanLibraryAndAutoLoad();
            if (wasLoaded != discLoaded || prevCount != library.size()) {
                renderHomeScreen();
            }
        }
    }

    private boolean hasStorageAccess() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            return Environment.isExternalStorageManager();
        }
        return checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE)
                == PackageManager.PERMISSION_GRANTED;
    }

    private void promptStorageAccess() {
        if (permDialogShown) return;
        permDialogShown = true;
        new AlertDialog.Builder(this)
                .setTitle("Storage Access Needed")
                .setMessage("UMDPlayer stores and reads extracted discs directly in /sdcard/UMDPlayer/. Please grant \"All files access\" to continue.")
                .setCancelable(true)
                .setPositiveButton("Allow", (d, w) -> openStoragePermissionSettings())
                .setNegativeButton("Not Now", null)
                .show();
    }

    private void openStoragePermissionSettings() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            try {
                Intent it = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName()));
                startActivity(it);
            } catch (Exception e) {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
        } else {
            requestPermissions(new String[]{
                    Manifest.permission.READ_EXTERNAL_STORAGE,
                    Manifest.permission.WRITE_EXTERNAL_STORAGE
            }, REQ_STORAGE_PERM);
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_STORAGE_PERM && hasStorageAccess()) {
            scanLibraryAndAutoLoad();
            renderHomeScreen();
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) UiUtil.hideSystemBars(this);
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        cancelExtract.set(true);
        if (isFinishing()) {
            UmdNative.closeDisc();
        }
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        if (extracting.get()) {
            cancelExtract.set(true);
            return;
        }
        if (inDiscMenu) {
            inDiscMenu = false;
            renderHomeScreen();
            return;
        }
        super.onBackPressed();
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

    private GradientDrawable gradientBg(int topCol, int botCol, float radiusDp) {
        GradientDrawable gd = new GradientDrawable(
                GradientDrawable.Orientation.TL_BR, new int[]{topCol, botCol});
        if (radiusDp > 0) gd.setCornerRadius(dp(radiusDp));
        return gd;
    }

    private File getUmdRootDir() {
        File umd = new File(Environment.getExternalStorageDirectory(), "UMDPlayer");
        if (hasStorageAccess() && !umd.exists()) {
            //noinspection ResultOfMethodCallIgnored
            umd.mkdirs();
        }
        return umd;
    }

    private void scanLibraryAndAutoLoad() {
        library.clear();
        File rootDir = getUmdRootDir();
        File[] children = rootDir.listFiles();
        if (children != null) {
            Arrays.sort(children, (a, b) -> a.getName().compareToIgnoreCase(b.getName()));
            for (File f : children) {
                if (!f.isDirectory()) continue;
                File umdDir = new File(f, "UMD_VIDEO");
                File streamDir = new File(umdDir, "STREAM");
                if (umdDir.isDirectory() && streamDir.isDirectory()) {
                    library.add(new DiscEntry(f.getName(), f.getAbsolutePath()));
                }
            }
        }

        if (library.isEmpty()) {
            selectedDir = null;
            discLoaded = false;
            return;
        }

        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String last = prefs.getString(KEY_LAST_DIR, null);
        String pick = library.get(0).dirPath;
        if (last != null) {
            for (DiscEntry e : library) {
                if (e.dirPath.equals(last)) { pick = last; break; }
            }
        }
        loadExtractedDisc(pick);
    }

    private boolean loadExtractedDisc(String dirPath) {
        String err = UmdNative.openDiscDir(dirPath);
        if (err != null) {
            discLoaded = false;
            selectedDir = null;
            return false;
        }
        selectedDir = dirPath;
        discLoaded = true;
        selAudioIdx = 0;
        selSubIdx = -1;
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putString(KEY_LAST_DIR, dirPath).apply();
        return true;
    }

    private void pickIso() {
        if (extracting.get()) return;
        if (!hasStorageAccess()) {
            permDialogShown = false;
            promptStorageAccess();
            return;
        }
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        startActivityForResult(intent, REQ_OPEN_ISO);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_OPEN_ISO || resultCode != RESULT_OK || data == null || data.getData() == null) {
            return;
        }
        Uri uri = data.getData();
        try {
            ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(uri, "r");
            if (pfd == null) {
                Toast.makeText(this, WRONG_ISO_MSG, Toast.LENGTH_LONG).show();
                return;
            }
            int fd = pfd.detachFd();
            startExtraction(fd);
        } catch (Exception e) {
            Toast.makeText(this, WRONG_ISO_MSG, Toast.LENGTH_LONG).show();
        }
    }

    private void startExtraction(int fd) {
        extracting.set(true);
        cancelExtract.set(false);

        // Sleek extraction progress overlay
        FrameLayout overlay = new FrameLayout(this);
        overlay.setBackgroundColor(Color.parseColor("#CC070A12"));
        overlay.setClickable(true);

        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER_HORIZONTAL);
        box.setBackground(roundBg(COL_CARD, COL_BORDER_HI, 18));
        box.setPadding(dp(28), dp(24), dp(28), dp(22));

        TextView heading = new TextView(this);
        heading.setText("Importing UMD Video...");
        heading.setTextColor(COL_TEXT);
        heading.setTextSize(TypedValue.COMPLEX_UNIT_SP, 19);
        heading.setTypeface(Typeface.DEFAULT_BOLD);
        box.addView(heading);

        TextView fileTv = new TextView(this);
        fileTv.setText("Validating ISO structure...");
        fileTv.setTextColor(COL_MUTED);
        fileTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        LinearLayout.LayoutParams flp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        flp.topMargin = dp(8);
        flp.bottomMargin = dp(14);
        box.addView(fileTv, flp);

        ProgressBar pb = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        pb.setMax(1000);
        pb.setProgress(0);
        box.addView(pb, new LinearLayout.LayoutParams(dp(420), dp(12)));

        TextView pctTv = new TextView(this);
        pctTv.setText("0%");
        pctTv.setTextColor(COL_ACCENT);
        pctTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        plp.topMargin = dp(10);
        plp.bottomMargin = dp(14);
        box.addView(pctTv, plp);

        Button cancelBtn = new Button(this);
        cancelBtn.setText("Cancel");
        cancelBtn.setAllCaps(false);
        cancelBtn.setTextColor(COL_TEXT);
        cancelBtn.setBackground(roundBg(COL_DISABLED, COL_BORDER, 10));
        cancelBtn.setPadding(dp(22), dp(8), dp(22), dp(8));
        cancelBtn.setOnClickListener(v -> cancelExtract.set(true));
        box.addView(cancelBtn);

        overlay.addView(box, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        root.addView(overlay, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        String destRoot = getUmdRootDir().getAbsolutePath();
        new Thread(() -> {
            String[] outDir = new String[1];
            String err = UmdNative.extractIsoFd(fd, destRoot, (done, total, curFile) -> {
                if (cancelExtract.get()) return true;
                int prog = (total > 0) ? (int) Math.min(1000L, (done * 1000L) / total) : 0;
                double doneMb = done / (1024.0 * 1024.0);
                double totMb = total / (1024.0 * 1024.0);
                uiHandler.post(() -> {
                    pb.setProgress(prog);
                    fileTv.setText(curFile);
                    pctTv.setText(String.format(Locale.US, "%.1f%%  (%.1f / %.1f MB)",
                            prog / 10.0, doneMb, totMb));
                });
                return false;
            }, outDir);

            uiHandler.post(() -> {
                extracting.set(false);
                root.removeView(overlay);
                if (err != null) {
                    if ("WRONG_ISO".equals(err)) {
                        Toast.makeText(this, WRONG_ISO_MSG, Toast.LENGTH_LONG).show();
                    } else {
                        Toast.makeText(this, err, Toast.LENGTH_LONG).show();
                    }
                    return;
                }
                scanLibraryAndAutoLoad();
                if (outDir[0] != null) loadExtractedDisc(outDir[0]);
                inDiscMenu = false;
                Toast.makeText(this, "Imported to /sdcard/UMDPlayer/" + UmdNative.getDiscId(),
                        Toast.LENGTH_SHORT).show();
                renderHomeScreen();
            });
        }, "UMDExtract").start();
    }

    private void addBackdrop() {
        View grad = new View(this);
        grad.setBackground(gradientBg(COL_BG_TOP, COL_BG_BOT, 0));
        root.addView(grad, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        if (discLoaded) {
            byte[] pic1 = UmdNative.getPic1Png();
            if (pic1 != null) {
                Bitmap bm = BitmapFactory.decodeByteArray(pic1, 0, pic1.length);
                if (bm != null) {
                    ImageView bg = new ImageView(this);
                    bg.setImageBitmap(bm);
                    bg.setScaleType(ImageView.ScaleType.CENTER_CROP);
                    bg.setAlpha(0.32f);
                    root.addView(bg, new FrameLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
                }
            }
        }

        // Soft horizontal scrim so text and buttons stay super crisp
        GradientDrawable scrim = new GradientDrawable(
                GradientDrawable.Orientation.LEFT_RIGHT,
                new int[]{ Color.parseColor("#E60A0E17"), Color.parseColor("#990A0E17"), Color.parseColor("#CC0A0E17") });
        View scrimView = new View(this);
        scrimView.setBackground(scrim);
        root.addView(scrimView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    }

    private Button makePrimaryButton(String text, boolean primary, boolean enabled, View.OnClickListener listener) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setEnabled(enabled);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setGravity(Gravity.CENTER_VERTICAL | Gravity.START);
        b.setPadding(dp(22), dp(13), dp(22), dp(13));

        if (!enabled) {
            b.setTextColor(COL_TEXT_DIS);
            b.setBackground(roundBg(COL_DISABLED, Color.parseColor("#1FFFFFFF"), 12));
            b.setAlpha(0.7f);
        } else if (primary) {
            b.setTextColor(Color.WHITE);
            b.setBackground(gradientBg(COL_ACCENT, COL_ACCENT_2, 12));
        } else {
            b.setTextColor(COL_TEXT);
            b.setBackground(roundBg(COL_CARD, COL_BORDER, 12));
        }
        b.setOnClickListener(listener);
        return b;
    }

    /** Modern landscape home screen with 3 core buttons: Import ISO, Play Movie, Exit. */
    private void renderHomeScreen() {
        root.removeAllViews();
        addBackdrop();

        LinearLayout container = new LinearLayout(this);
        container.setOrientation(LinearLayout.VERTICAL);
        container.setPadding(dp(34), dp(24), dp(34), dp(20));

        // Main 2-column row
        LinearLayout mainRow = new LinearLayout(this);
        mainRow.setOrientation(LinearLayout.HORIZONTAL);
        mainRow.setGravity(Gravity.CENTER_VERTICAL);

        // Left column: Brand + 3 hero buttons
        LinearLayout leftCol = new LinearLayout(this);
        leftCol.setOrientation(LinearLayout.VERTICAL);

        LinearLayout brandRow = new LinearLayout(this);
        brandRow.setOrientation(LinearLayout.HORIZONTAL);
        brandRow.setGravity(Gravity.CENTER_VERTICAL);
        ImageView logo = new ImageView(this);
        logo.setImageResource(R.drawable.ic_launcher);
        LinearLayout.LayoutParams llp = new LinearLayout.LayoutParams(dp(44), dp(44));
        llp.rightMargin = dp(12);
        brandRow.addView(logo, llp);

        LinearLayout brandText = new LinearLayout(this);
        brandText.setOrientation(LinearLayout.VERTICAL);
        TextView appTitle = new TextView(this);
        appTitle.setText("UMDPlayer");
        appTitle.setTextColor(COL_TEXT);
        appTitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 27);
        appTitle.setTypeface(Typeface.DEFAULT_BOLD);
        brandText.addView(appTitle);

        TextView subtitle = new TextView(this);
        subtitle.setText("PSP UMD Video Player • Powered by psprecomp");
        subtitle.setTextColor(COL_MUTED);
        subtitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        brandText.addView(subtitle);
        brandRow.addView(brandText);

        LinearLayout.LayoutParams brLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        brLp.bottomMargin = dp(24);
        leftCol.addView(brandRow, brLp);

        Button importBtn = makePrimaryButton("Import ISO", false, true, v -> pickIso());
        LinearLayout.LayoutParams b1Lp = new LinearLayout.LayoutParams(dp(270), ViewGroup.LayoutParams.WRAP_CONTENT);
        b1Lp.bottomMargin = dp(12);
        leftCol.addView(importBtn, b1Lp);

        Button playBtn = makePrimaryButton("Play Movie", true, discLoaded, v -> {
            inDiscMenu = true;
            activeTab = 0;
            renderDiscMenuScreen();
        });
        LinearLayout.LayoutParams b2Lp = new LinearLayout.LayoutParams(dp(270), ViewGroup.LayoutParams.WRAP_CONTENT);
        b2Lp.bottomMargin = dp(12);
        leftCol.addView(playBtn, b2Lp);

        Button exitBtn = makePrimaryButton("Exit", false, true, v -> {
            UmdNative.closeDisc();
            finishAffinity();
        });
        LinearLayout.LayoutParams b3Lp = new LinearLayout.LayoutParams(dp(270), ViewGroup.LayoutParams.WRAP_CONTENT);
        leftCol.addView(exitBtn, b3Lp);

        mainRow.addView(leftCol, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        // Right column: Modern glass disc preview card
        View spacer = new View(this);
        mainRow.addView(spacer, new LinearLayout.LayoutParams(dp(36), 1));

        LinearLayout previewCard = new LinearLayout(this);
        previewCard.setOrientation(LinearLayout.VERTICAL);
        previewCard.setBackground(roundBg(COL_GLASS, discLoaded ? COL_BORDER_HI : COL_BORDER, 18));
        previewCard.setPadding(dp(22), dp(20), dp(22), dp(20));

        if (discLoaded) {
            byte[] icon0 = UmdNative.getIcon0Png();
            if (icon0 != null) {
                Bitmap bm = BitmapFactory.decodeByteArray(icon0, 0, icon0.length);
                if (bm != null) {
                    ImageView iv = new ImageView(this);
                    iv.setImageBitmap(bm);
                    iv.setScaleType(ImageView.ScaleType.CENTER_CROP);
                    LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT, dp(138));
                    ilp.bottomMargin = dp(14);
                    previewCard.addView(iv, ilp);
                }
            }
            TextView discTitle = new TextView(this);
            discTitle.setText(UmdNative.getTitle());
            discTitle.setTextColor(COL_TEXT);
            discTitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
            discTitle.setTypeface(Typeface.DEFAULT_BOLD);
            previewCard.addView(discTitle);

            TextView meta = new TextView(this);
            meta.setText(String.format(Locale.US, "%s  •  Sys %s  •  %d playlists  •  %d streams",
                    UmdNative.getDiscId(), UmdNative.getSystemVer(),
                    UmdNative.getPlaylistCount(), UmdNative.getClipCount()));
            meta.setTextColor(COL_MUTED);
            meta.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
            LinearLayout.LayoutParams mlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            mlp.topMargin = dp(4);
            previewCard.addView(meta, mlp);

            TextView savedHint = new TextView(this);
            savedHint.setText("Saved in /sdcard/UMDPlayer/" + UmdNative.getDiscId());
            savedHint.setTextColor(COL_ACCENT);
            savedHint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
            LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            slp.topMargin = dp(8);
            previewCard.addView(savedHint, slp);
        } else {
            previewCard.setGravity(Gravity.CENTER);
            TextView emptyIcon = new TextView(this);
            emptyIcon.setText("UMD");
            emptyIcon.setTextColor(COL_ACCENT);
            emptyIcon.setTextSize(TypedValue.COMPLEX_UNIT_SP, 28);
            emptyIcon.setTypeface(Typeface.DEFAULT_BOLD);
            previewCard.addView(emptyIcon);

            TextView emptyTitle = new TextView(this);
            emptyTitle.setText("No UMD Video Imported Yet");
            emptyTitle.setTextColor(COL_TEXT);
            emptyTitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17);
            emptyTitle.setTypeface(Typeface.DEFAULT_BOLD);
            LinearLayout.LayoutParams etlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            etlp.topMargin = dp(10);
            previewCard.addView(emptyTitle, etlp);

            TextView emptySub = new TextView(this);
            emptySub.setText("Tap \"Import ISO\" to extract a UMD Video disc into /sdcard/UMDPlayer/. It will be remembered automatically.");
            emptySub.setTextColor(COL_MUTED);
            emptySub.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            emptySub.setGravity(Gravity.CENTER);
            LinearLayout.LayoutParams eslp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            eslp.topMargin = dp(6);
            previewCard.addView(emptySub, eslp);
        }

        mainRow.addView(previewCard, new LinearLayout.LayoutParams(0, dp(250), 1f));
        container.addView(mainRow, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));

        // Bottom library selector strip (shows remembered extracted discs)
        if (!library.isEmpty()) {
            HorizontalScrollView hsv = new HorizontalScrollView(this);
            hsv.setHorizontalScrollBarEnabled(false);
            LinearLayout strip = new LinearLayout(this);
            strip.setOrientation(LinearLayout.HORIZONTAL);
            strip.setGravity(Gravity.CENTER_VERTICAL);

            TextView libLbl = new TextView(this);
            libLbl.setText("LIBRARY  ");
            libLbl.setTextColor(COL_MUTED);
            libLbl.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
            libLbl.setTypeface(Typeface.DEFAULT_BOLD);
            strip.addView(libLbl);

            for (DiscEntry e : library) {
                boolean active = e.dirPath.equals(selectedDir);
                TextView chip = new TextView(this);
                chip.setText(e.catalogId);
                chip.setTextColor(active ? Color.WHITE : COL_MUTED);
                chip.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
                chip.setTypeface(active ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
                chip.setBackground(roundBg(active ? COL_ACCENT : COL_CARD,
                        active ? COL_ACCENT : COL_BORDER, 16));
                chip.setPadding(dp(14), dp(6), dp(14), dp(6));
                LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                clp.rightMargin = dp(8);
                chip.setOnClickListener(v -> {
                    loadExtractedDisc(e.dirPath);
                    renderHomeScreen();
                });
                strip.addView(chip, clp);
            }
            hsv.addView(strip);
            container.addView(hsv, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }

        root.addView(container, new FrameLayout.LayoutParams(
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

    /** Disc menu shown after tapping "Play Movie": Playlists, Episodes, Setup, RCO Art. */
    private void renderDiscMenuScreen() {
        root.removeAllViews();
        addBackdrop();

        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);

        // Header
        LinearLayout hdr = new LinearLayout(this);
        hdr.setOrientation(LinearLayout.HORIZONTAL);
        hdr.setGravity(Gravity.CENTER_VERTICAL);
        hdr.setBackgroundColor(Color.parseColor("#CC0D121D"));
        hdr.setPadding(dp(20), dp(12), dp(20), dp(12));

        Button backBtn = new Button(this);
        backBtn.setText("← Home");
        backBtn.setAllCaps(false);
        backBtn.setTextColor(COL_TEXT);
        backBtn.setBackground(roundBg(COL_CARD, COL_BORDER, 8));
        backBtn.setPadding(dp(14), dp(8), dp(14), dp(8));
        backBtn.setOnClickListener(v -> {
            inDiscMenu = false;
            renderHomeScreen();
        });
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        blp.rightMargin = dp(14);
        hdr.addView(backBtn, blp);

        TextView titleTv = new TextView(this);
        titleTv.setText(UmdNative.getTitle());
        titleTv.setTextColor(COL_TEXT);
        titleTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18);
        titleTv.setTypeface(Typeface.DEFAULT_BOLD);
        hdr.addView(titleTv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        TextView idBadge = new TextView(this);
        idBadge.setText(UmdNative.getDiscId());
        idBadge.setTextColor(COL_ACCENT);
        idBadge.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        idBadge.setTypeface(Typeface.DEFAULT_BOLD);
        hdr.addView(idBadge);
        page.addView(hdr);

        // Tabs bar
        LinearLayout tabs = new LinearLayout(this);
        tabs.setOrientation(LinearLayout.HORIZONTAL);
        tabs.setPadding(dp(20), dp(10), dp(20), dp(8));
        String[] tabNames = {"Playlists", "Episodes", "Audio & Subs", "RCO Art"};
        for (int i = 0; i < 4; i++) {
            final int ti = i;
            TextView tv = new TextView(this);
            tv.setText(tabNames[i]);
            tv.setGravity(Gravity.CENTER);
            tv.setTextColor(COL_TEXT);
            tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            tv.setTypeface(activeTab == i ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
            tv.setBackground(roundBg(activeTab == i ? COL_ACCENT : COL_GLASS,
                    activeTab == i ? COL_ACCENT : COL_BORDER, 8));
            tv.setPadding(dp(8), dp(9), dp(8), dp(9));
            LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i < 3) tlp.rightMargin = dp(8);
            tv.setOnClickListener(v -> {
                activeTab = ti;
                renderDiscMenuScreen();
            });
            tabs.addView(tv, tlp);
        }
        page.addView(tabs);

        ScrollView sv = new ScrollView(this);
        LinearLayout body = new LinearLayout(this);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(dp(20), dp(4), dp(20), dp(24));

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
            GridLayout grid = new GridLayout(this);
            grid.setColumnCount(2);
            for (int i = 0; i < n; i++) {
                String raw = UmdNative.getPlaylistName(i);
                if (!raw.contains("_Ep")) continue;
                int ci = UmdNative.getPlaylistClipIndex(i);
                if (ci < 0) continue;
                double start = UmdNative.getPlaylistStartSec(i);
                double dur = UmdNative.getPlaylistDurationSec(i);
                String disp = prettyPlName(raw);
                View row = makeRow(disp,
                        fmtTime(start) + "  •  " + fmtTime(dur),
                        "▶", v -> launchPlayback(ci, start, disp));
                GridLayout.LayoutParams glp = new GridLayout.LayoutParams();
                glp.width = 0;
                glp.columnSpec = GridLayout.spec(GridLayout.UNDEFINED, 1f);
                glp.setMargins(dp(4), dp(4), dp(4), dp(4));
                grid.addView(row, glp);
            }
            body.addView(grid);
        } else if (activeTab == 2) {
            int mc = UmdNative.getMainClipIndex();
            String[] aud = UmdNative.getClipAudioTracks(mc);
            String[] sub = UmdNative.getClipSubTracks(mc);

            body.addView(makeSectionHeader("Audio Track (ATRAC3+)"));
            for (int i = 0; i < aud.length; i++) {
                final int ai = i;
                body.addView(makeChoiceRow("Track " + (i + 1) + ": " + langLabel(aud[i]),
                        selAudioIdx == i, v -> {
                            selAudioIdx = ai;
                            renderDiscMenuScreen();
                        }));
            }

            body.addView(makeSectionHeader("Subtitle Track (PNG)"));
            body.addView(makeChoiceRow("Off", selSubIdx < 0, v -> {
                selSubIdx = -1;
                renderDiscMenuScreen();
            }));
            for (int i = 0; i < sub.length; i++) {
                final int si = i;
                body.addView(makeChoiceRow("Sub " + (i + 1) + ": " + langLabel(sub[i]),
                        selSubIdx == i, v -> {
                            selSubIdx = si;
                            renderDiscMenuScreen();
                        }));
            }
        } else {
            int rn = UmdNative.getRcoImageCount();
            body.addView(makeSectionHeader(UmdNative.getRcoName() + " (" + rn + " PNG textures)"));
            GridLayout grid = new GridLayout(this);
            grid.setColumnCount(3);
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
                                ViewGroup.LayoutParams.MATCH_PARENT, dp(42)));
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
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(10);
        lp.bottomMargin = dp(6);
        tv.setLayoutParams(lp);
        return tv;
    }

    private View makeRow(String title, String subtitle, String action, View.OnClickListener onClick) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setBackground(roundBg(COL_CARD, COL_BORDER, 10));
        row.setPadding(dp(16), dp(12), dp(16), dp(12));
        row.setOnClickListener(onClick);

        LinearLayout left = new LinearLayout(this);
        left.setOrientation(LinearLayout.VERTICAL);
        TextView t = new TextView(this);
        t.setText(title);
        t.setTextColor(COL_TEXT);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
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
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        tv.setTypeface(selected ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
        tv.setBackground(roundBg(selected ? COL_ACCENT : COL_CARD,
                selected ? COL_ACCENT : COL_BORDER, 10));
        tv.setPadding(dp(16), dp(12), dp(16), dp(12));
        tv.setOnClickListener(onClick);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(8);
        tv.setLayoutParams(lp);
        return tv;
    }
}
