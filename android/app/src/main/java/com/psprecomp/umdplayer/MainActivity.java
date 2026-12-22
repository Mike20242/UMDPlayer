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
import android.graphics.Outline;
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
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewOutlineProvider;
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
import java.io.FileInputStream;
import java.nio.charset.StandardCharsets;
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

    private enum Screen { HOME, LIBRARY, DISC_MENU }

    // Palette
    private static final int COL_BG_TOP    = Color.parseColor("#0B0F18");
    private static final int COL_BG_BOT    = Color.parseColor("#182032");
    private static final int COL_CARD      = Color.parseColor("#E61A2232");
    private static final int COL_BORDER    = Color.parseColor("#33FFFFFF");
    private static final int COL_ACCENT    = Color.parseColor("#3B8BFF");
    private static final int COL_TEXT      = Color.parseColor("#FFFFFF");
    private static final int COL_MUTED     = Color.parseColor("#B8C4D8");
    private static final int COL_DISABLED  = Color.parseColor("#66444B58");

    private static final class DiscEntry {
        final String catalogId;
        final String dirPath;
        final String title;
        final File   posterFile; // prefers PIC1.PNG, falls back to ICON0.PNG
        DiscEntry(String catalogId, String dirPath, String title, File posterFile) {
            this.catalogId = catalogId;
            this.dirPath = dirPath;
            this.title = title;
            this.posterFile = posterFile;
        }
    }

    private static boolean splashPlayedThisProcess = false;

    private FrameLayout root;
    private SplashView activeSplash = null;
    private View homeHeroText = null;
    private View homeTopRight = null;
    private View homeDock = null;
    private final Handler uiHandler = new Handler(Looper.getMainLooper());
    private final List<DiscEntry> library = new ArrayList<>();
    private String selectedDir = null;
    private boolean discLoaded = false;
    private Screen currentScreen = Screen.HOME;
    private Screen discMenuReturn = Screen.HOME;
    private int activeTab = 0; // 0=Playlists, 1=Episodes, 2=Audio/Subs, 3=RCO Art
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
        renderCurrentScreen();

        boolean showSplash = (savedInstanceState == null && !splashPlayedThisProcess);
        if (showSplash) {
            splashPlayedThisProcess = true;
            SplashView splash = new SplashView(this, () -> {
                if (activeSplash != null) {
                    root.removeView(activeSplash);
                    activeSplash = null;
                }
                UiUtil.hideSystemBars(this);
                if (!hasStorageAccess()) {
                    promptStorageAccess();
                }
            });
            activeSplash = splash;
            splash.setElevation(dp(64));
            splash.setTranslationZ(dp(64));
            root.addView(splash, new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        } else if (!hasStorageAccess()) {
            promptStorageAccess();
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (activeSplash != null) return;
        if (!extracting.get() && currentScreen != Screen.DISC_MENU && hasStorageAccess()) {
            boolean wasLoaded = discLoaded;
            int prevCount = library.size();
            scanLibraryAndAutoLoad();
            if (wasLoaded != discLoaded || prevCount != library.size()) {
                if (library.isEmpty() && currentScreen == Screen.LIBRARY) {
                    currentScreen = Screen.HOME;
                }
                renderCurrentScreen();
            }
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
        if (activeSplash != null) {
            activeSplash.skip();
            return;
        }
        if (extracting.get()) {
            cancelExtract.set(true);
            return;
        }
        if (currentScreen == Screen.DISC_MENU) {
            currentScreen = discMenuReturn;
            renderCurrentScreen();
            return;
        }
        if (currentScreen == Screen.LIBRARY) {
            currentScreen = Screen.HOME;
            renderCurrentScreen();
            return;
        }
        super.onBackPressed();
    }

    private void renderCurrentScreen() {
        switch (currentScreen) {
            case LIBRARY:   renderLibraryScreen(); break;
            case DISC_MENU: renderDiscMenuScreen(); break;
            default:        renderHomeScreen(); break;
        }
    }

    /* ---- Helpers ---------------------------------------------------------- */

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

    private GradientDrawable gradientBg(int topCol, int botCol, float radiusDp, int stroke) {
        GradientDrawable gd = new GradientDrawable(
                GradientDrawable.Orientation.TL_BR, new int[]{topCol, botCol});
        if (radiusDp > 0) gd.setCornerRadius(dp(radiusDp));
        if (stroke != 0) gd.setStroke(dp(1), stroke);
        return gd;
    }

    private void clipRounded(View v, float radiusDp) {
        final float r = dp(radiusDp);
        v.setOutlineProvider(new ViewOutlineProvider() {
            @Override public void getOutline(View view, Outline outline) {
                outline.setRoundRect(0, 0, view.getWidth(), view.getHeight(), r);
            }
        });
        v.setClipToOutline(true);
    }

    private int rd16le(byte[] b, int o) {
        return (b[o] & 0xFF) | ((b[o + 1] & 0xFF) << 8);
    }

    private int rd32le(byte[] b, int o) {
        return (b[o] & 0xFF) | ((b[o + 1] & 0xFF) << 8)
                | ((b[o + 2] & 0xFF) << 16) | ((b[o + 3] & 0xFF) << 24);
    }

    /** Lightweight standalone PARAM.SFO TITLE reader for Library poster cards. */
    private String readSfoTitle(File sfoFile, String fallback) {
        if (!sfoFile.isFile() || sfoFile.length() < 0x14 || sfoFile.length() > 65536) {
            return fallback;
        }
        try (FileInputStream fis = new FileInputStream(sfoFile)) {
            byte[] d = new byte[(int) sfoFile.length()];
            int got = fis.read(d);
            if (got < 0x14) return fallback;
            if (d[0] != 0 || d[1] != 'P' || d[2] != 'S' || d[3] != 'F') return fallback;
            int keyOff = rd32le(d, 0x08);
            int valOff = rd32le(d, 0x0C);
            int count  = rd32le(d, 0x10);
            if (count > 256) return fallback;
            for (int i = 0; i < count; i++) {
                int e = 0x14 + i * 16;
                if (e + 16 > got) break;
                int ko = rd16le(d, e);
                int dlen = rd32le(d, e + 4);
                int dof = rd32le(d, e + 12);
                if (keyOff + ko >= got || valOff + dof + dlen > got) break;
                int kend = keyOff + ko;
                while (kend < got && d[kend] != 0) kend++;
                String key = new String(d, keyOff + ko, kend - (keyOff + ko), StandardCharsets.US_ASCII);
                if ("TITLE".equals(key)) {
                    int end = valOff + dof + dlen;
                    while (end > valOff + dof && d[end - 1] == 0) end--;
                    String t = new String(d, valOff + dof, end - (valOff + dof), StandardCharsets.UTF_8);
                    return t.isEmpty() ? fallback : t;
                }
            }
        } catch (Exception ignored) {}
        return fallback;
    }

    private boolean deleteRecursive(File f) {
        if (f == null || !f.exists()) return true;
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children != null) {
                for (File c : children) {
                    if (!deleteRecursive(c)) return false;
                }
            }
        }
        return f.delete();
    }

    /* ---- Storage permission & library ------------------------------------ */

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
                startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName())));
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
            renderCurrentScreen();
        }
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
                    String title = readSfoTitle(new File(umdDir, "PARAM.SFO"), f.getName());
                    File pic1 = new File(umdDir, "PIC1.PNG");
                    File icon0 = new File(umdDir, "ICON0.PNG");
                    File poster = pic1.isFile() ? pic1 : (icon0.isFile() ? icon0 : null);
                    library.add(new DiscEntry(f.getName(), f.getAbsolutePath(), title, poster));
                }
            }
        }

        if (library.isEmpty()) {
            UmdNative.closeDisc();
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

    private void confirmDeleteDisc(DiscEntry entry) {
        new AlertDialog.Builder(this)
                .setTitle("Delete \"" + entry.title + "\"?")
                .setMessage("Permanently delete this imported UMD Video from /sdcard/UMDPlayer/" + entry.catalogId + "/?")
                .setPositiveButton("Delete", (d, w) -> {
                    boolean wasActive = entry.dirPath.equals(selectedDir);
                    if (wasActive) {
                        UmdNative.closeDisc();
                        selectedDir = null;
                        discLoaded = false;
                    }
                    boolean ok = deleteRecursive(new File(entry.dirPath));
                    scanLibraryAndAutoLoad();
                    if (ok) {
                        Toast.makeText(this, "Deleted " + entry.catalogId, Toast.LENGTH_SHORT).show();
                    } else {
                        Toast.makeText(this, "Failed to delete " + entry.catalogId, Toast.LENGTH_SHORT).show();
                    }
                    if (library.isEmpty()) {
                        currentScreen = Screen.HOME;
                    }
                    renderCurrentScreen();
                })
                .setNegativeButton("Keep", null)
                .show();
    }

    /* ---- ISO import & extraction ----------------------------------------- */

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
            startExtraction(pfd.detachFd());
        } catch (Exception e) {
            Toast.makeText(this, WRONG_ISO_MSG, Toast.LENGTH_LONG).show();
        }
    }

    private void setHomeChromeVisible(boolean visible) {
        int vis = visible ? View.VISIBLE : View.GONE;
        if (homeHeroText != null) homeHeroText.setVisibility(vis);
        if (homeTopRight != null) homeTopRight.setVisibility(vis);
        if (homeDock != null) homeDock.setVisibility(vis);
    }

    private void showAboutDialog() {
        String msg =
                "UMDPlayer v0.1.0-exp\n"
                + "Experimental PSP UMD Video player for Android (arm64-v8a).\n\n"
                + "Functions:\n"
                + "• Import & validate UMD Video ISOs (rejects non-video ISOs)\n"
                + "• Extract and remember discs in /sdcard/UMDPlayer/<catalog_id>/\n"
                + "• Streaming-style Library with hold-to-delete\n"
                + "• Hardware H.264 video (MediaCodec) & ATRAC3+ audio (AudioTrack)\n"
                + "• Multi-track audio, time-synced PNG subtitles & EP-map seeking\n"
                + "• Built-in RCO menu texture browser\n\n"
                + "Credits:\n"
                + "• Built on psprecomp (MIT License)\n"
                + "  https://github.com/sp00nznet/psprecomp\n"
                + "• ATRAC3+ audio decoded via minimal FFmpeg libavcodec (LGPL-2.1+)";

        new AlertDialog.Builder(this)
                .setTitle("About UMDPlayer")
                .setMessage(msg)
                .setPositiveButton("Close", null)
                .show();
    }

    private void startExtraction(int fd) {
        extracting.set(true);
        cancelExtract.set(false);
        setHomeChromeVisible(false);

        FrameLayout overlay = new FrameLayout(this);
        overlay.setBackgroundColor(Color.parseColor("#F5070A12"));
        overlay.setClickable(true);

        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER_HORIZONTAL);
        box.setBackground(roundBg(COL_CARD, Color.parseColor("#6656A6FF"), 20));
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
        cancelBtn.setBackground(roundBg(Color.parseColor("#2A3242"), COL_BORDER, 10));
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
                setHomeChromeVisible(true);
                if (err != null) {
                    Toast.makeText(this,
                            "WRONG_ISO".equals(err) ? WRONG_ISO_MSG : err,
                            Toast.LENGTH_LONG).show();
                    return;
                }
                scanLibraryAndAutoLoad();
                if (outDir[0] != null) loadExtractedDisc(outDir[0]);
                currentScreen = Screen.HOME;
                Toast.makeText(this, "Imported to /sdcard/UMDPlayer/" + UmdNative.getDiscId(),
                        Toast.LENGTH_SHORT).show();
                renderCurrentScreen();
            });
        }, "UMDExtract").start();
    }

    /* ---- Backdrops -------------------------------------------------------- */

    private void addHeroBackdrop(boolean dimForMenu) {
        View grad = new View(this);
        grad.setBackground(gradientBg(
                discLoaded ? Color.parseColor("#18120B") : Color.parseColor("#0D1526"),
                discLoaded ? Color.parseColor("#0C0F16") : Color.parseColor("#1C2C4D"),
                0, 0));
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
                    bg.setAlpha(dimForMenu ? 0.30f : 0.92f);
                    root.addView(bg, new FrameLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
                }
            }
        }

        if (dimForMenu) {
            View dark = new View(this);
            dark.setBackgroundColor(Color.parseColor("#A80A0D14"));
            root.addView(dark, new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        } else {
            // Subtle Apple TV-style top-left & bottom vignette so hero art breathes!
            GradientDrawable topVignette = new GradientDrawable(
                    GradientDrawable.Orientation.TOP_BOTTOM,
                    new int[]{ Color.parseColor("#A0000000"), Color.parseColor("#20000000"), Color.parseColor("#00000000") });
            View tv = new View(this);
            tv.setBackground(topVignette);
            root.addView(tv, new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(190), Gravity.TOP));

            GradientDrawable botVignette = new GradientDrawable(
                    GradientDrawable.Orientation.BOTTOM_TOP,
                    new int[]{ Color.parseColor("#B8000000"), Color.parseColor("#38000000"), Color.parseColor("#00000000") });
            View bv = new View(this);
            bv.setBackground(botVignette);
            root.addView(bv, new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(185), Gravity.BOTTOM));
        }
    }

    /** Apple TV-style rounded icon tile inside the floating glass dock. */
    private View makeDockTile(String label, int iconRes, int colStart, int colEnd,
                              boolean enabled, View.OnClickListener onClick) {
        LinearLayout tile = new LinearLayout(this);
        tile.setOrientation(LinearLayout.VERTICAL);
        tile.setGravity(Gravity.CENTER);
        tile.setPadding(dp(12), dp(12), dp(12), dp(12));
        tile.setEnabled(enabled);

        if (enabled) {
            tile.setBackground(gradientBg(colStart, colEnd, 18, Color.parseColor("#40FFFFFF")));
            tile.setElevation(dp(8));
            tile.setOnClickListener(onClick);
        } else {
            tile.setBackground(roundBg(COL_DISABLED, Color.parseColor("#22FFFFFF"), 18));
            tile.setAlpha(0.55f);
        }

        ImageView iv = new ImageView(this);
        iv.setImageResource(iconRes);
        iv.setScaleType(ImageView.ScaleType.FIT_CENTER);
        iv.setColorFilter(enabled ? Color.WHITE : Color.parseColor("#A8B2C4"));
        LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(dp(32), dp(32));
        ilp.gravity = Gravity.CENTER_HORIZONTAL;
        ilp.bottomMargin = dp(6);
        tile.addView(iv, ilp);

        TextView tv = new TextView(this);
        tv.setText(label);
        tv.setTextColor(enabled ? Color.WHITE : Color.parseColor("#A8B2C4"));
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setGravity(Gravity.CENTER);
        tv.setTextAlignment(View.TEXT_ALIGNMENT_CENTER);
        tv.setIncludeFontPadding(false);
        tv.setSingleLine(true);
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        tlp.gravity = Gravity.CENTER_HORIZONTAL;
        tile.addView(tv, tlp);

        return tile;
    }

    /* ---- Screen 1: Apple TV-style Home Screen ----------------------------- */

    private void renderHomeScreen() {
        root.removeAllViews();
        addHeroBackdrop(false);

        // Top-left hero title (bold showcase typography)
        LinearLayout heroText = new LinearLayout(this);
        heroText.setOrientation(LinearLayout.VERTICAL);
        heroText.setPadding(dp(36), dp(28), dp(36), 0);

        TextView titleTv = new TextView(this);
        titleTv.setText(discLoaded ? UmdNative.getTitle() : "UMDPlayer");
        titleTv.setTextColor(COL_TEXT);
        titleTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, discLoaded ? 34 : 38);
        titleTv.setTypeface(Typeface.DEFAULT_BOLD);
        titleTv.setShadowLayer(dp(12), 0, dp(2), Color.parseColor("#CC000000"));
        titleTv.setMaxLines(2);
        titleTv.setEllipsize(TextUtils.TruncateAt.END);
        heroText.addView(titleTv);

        TextView subTv = new TextView(this);
        if (discLoaded) {
            subTv.setText(String.format(Locale.US, "%s  •  UMD Video  •  %d Playlists",
                    UmdNative.getDiscId(), UmdNative.getPlaylistCount()));
        } else {
            subTv.setText("Import a PSP UMD Video ISO to get started");
        }
        subTv.setTextColor(Color.parseColor("#E6FFFFFF"));
        subTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        subTv.setShadowLayer(dp(8), 0, dp(1), Color.parseColor("#CC000000"));
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        slp.topMargin = dp(4);
        heroText.addView(subTv, slp);

        root.addView(heroText, new FrameLayout.LayoutParams(
                dp(520), ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.START));
        homeHeroText = heroText;

        // Minimal top-right brand pill + About button
        LinearLayout topRight = new LinearLayout(this);
        topRight.setOrientation(LinearLayout.HORIZONTAL);
        topRight.setGravity(Gravity.CENTER_VERTICAL);

        TextView aboutBtn = new TextView(this);
        aboutBtn.setText("About");
        aboutBtn.setTextColor(Color.WHITE);
        aboutBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        aboutBtn.setTypeface(Typeface.DEFAULT_BOLD);
        aboutBtn.setBackground(roundBg(Color.parseColor("#66000000"), Color.parseColor("#55FFFFFF"), 20));
        aboutBtn.setPadding(dp(14), dp(7), dp(14), dp(7));
        aboutBtn.setOnClickListener(v -> showAboutDialog());
        LinearLayout.LayoutParams abLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        abLp.rightMargin = dp(8);
        topRight.addView(aboutBtn, abLp);

        LinearLayout brandPill = new LinearLayout(this);
        brandPill.setOrientation(LinearLayout.HORIZONTAL);
        brandPill.setGravity(Gravity.CENTER_VERTICAL);
        brandPill.setBackground(roundBg(Color.parseColor("#55000000"), Color.parseColor("#44FFFFFF"), 20));
        brandPill.setPadding(dp(10), dp(6), dp(14), dp(6));

        ImageView miniLogo = new ImageView(this);
        miniLogo.setImageResource(R.drawable.ic_launcher);
        LinearLayout.LayoutParams mlp = new LinearLayout.LayoutParams(dp(20), dp(20));
        mlp.rightMargin = dp(7);
        brandPill.addView(miniLogo, mlp);

        TextView miniTxt = new TextView(this);
        miniTxt.setText("UMDPlayer");
        miniTxt.setTextColor(Color.WHITE);
        miniTxt.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        miniTxt.setTypeface(Typeface.DEFAULT_BOLD);
        brandPill.addView(miniTxt);
        topRight.addView(brandPill);

        FrameLayout.LayoutParams bpLp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.END);
        bpLp.topMargin = dp(28);
        bpLp.rightMargin = dp(32);
        root.addView(topRight, bpLp);
        homeTopRight = topRight;

        // Floating frosted-glass Apple TV-style dock with 3 tiles:
        // Import ISO | Play Movie | Library
        boolean hasDisc = !library.isEmpty() && discLoaded;

        LinearLayout dock = new LinearLayout(this);
        dock.setOrientation(LinearLayout.HORIZONTAL);
        dock.setGravity(Gravity.CENTER);
        dock.setBackground(roundBg(Color.parseColor("#66E6ECF5"), Color.parseColor("#88FFFFFF"), 28));
        dock.setPadding(dp(16), dp(14), dp(16), dp(14));
        dock.setElevation(dp(14));

        int tileW = dp(168);
        int tileH = dp(96);
        int gap = dp(14);

        View importTile = makeDockTile("Import ISO", R.drawable.ic_import_iso,
                Color.parseColor("#3B8BFF"), Color.parseColor("#1D4ED8"),
                true, v -> pickIso());
        LinearLayout.LayoutParams t1Lp = new LinearLayout.LayoutParams(tileW, tileH);
        t1Lp.rightMargin = gap;
        dock.addView(importTile, t1Lp);

        View playTile = makeDockTile("Play Movie", R.drawable.ic_play_movie,
                Color.parseColor("#1E2430"), Color.parseColor("#0A0C10"),
                hasDisc, v -> {
                    discMenuReturn = Screen.HOME;
                    currentScreen = Screen.DISC_MENU;
                    activeTab = 0;
                    renderCurrentScreen();
                });
        LinearLayout.LayoutParams t2Lp = new LinearLayout.LayoutParams(tileW, tileH);
        t2Lp.rightMargin = gap;
        dock.addView(playTile, t2Lp);

        View libTile = makeDockTile("Library", R.drawable.ic_library,
                Color.parseColor("#FF5C77"), Color.parseColor("#D61F5A"),
                !library.isEmpty(), v -> {
                    currentScreen = Screen.LIBRARY;
                    renderCurrentScreen();
                });
        dock.addView(libTile, new LinearLayout.LayoutParams(tileW, tileH));

        FrameLayout.LayoutParams dockLp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        dockLp.bottomMargin = dp(24);
        root.addView(dock, dockLp);
        homeDock = dock;
        if (extracting.get()) setHomeChromeVisible(false);
    }

    /* ---- Screen 2: Streaming-Service-Style Library ------------------------ */

    private void renderLibraryScreen() {
        root.removeAllViews();
        addHeroBackdrop(true);

        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);

        // Clean streaming header
        LinearLayout hdr = new LinearLayout(this);
        hdr.setOrientation(LinearLayout.HORIZONTAL);
        hdr.setGravity(Gravity.CENTER_VERTICAL);
        hdr.setPadding(dp(28), dp(18), dp(28), dp(12));

        Button homeBtn = new Button(this);
        homeBtn.setText("← Home");
        homeBtn.setAllCaps(false);
        homeBtn.setTextColor(Color.WHITE);
        homeBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        homeBtn.setBackground(roundBg(Color.parseColor("#33FFFFFF"), Color.parseColor("#44FFFFFF"), 20));
        homeBtn.setPadding(dp(16), dp(8), dp(16), dp(8));
        homeBtn.setOnClickListener(v -> {
            currentScreen = Screen.HOME;
            renderCurrentScreen();
        });
        LinearLayout.LayoutParams hlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hlp.rightMargin = dp(18);
        hdr.addView(homeBtn, hlp);

        LinearLayout titleCol = new LinearLayout(this);
        titleCol.setOrientation(LinearLayout.VERTICAL);
        TextView hTitle = new TextView(this);
        hTitle.setText("Library");
        hTitle.setTextColor(COL_TEXT);
        hTitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 24);
        hTitle.setTypeface(Typeface.DEFAULT_BOLD);
        titleCol.addView(hTitle);

        TextView hSub = new TextView(this);
        hSub.setText(String.format(Locale.US, "%d %s  •  Tap to open  •  Hold to delete",
                library.size(), library.size() == 1 ? "Title" : "Titles"));
        hSub.setTextColor(COL_MUTED);
        hSub.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        titleCol.addView(hSub);
        hdr.addView(titleCol, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button addBtn = new Button(this);
        addBtn.setText("+ Import ISO");
        addBtn.setAllCaps(false);
        addBtn.setTextColor(Color.WHITE);
        addBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        addBtn.setTypeface(Typeface.DEFAULT_BOLD);
        addBtn.setBackground(gradientBg(Color.parseColor("#3B8BFF"), Color.parseColor("#1D4ED8"), 20, 0));
        addBtn.setPadding(dp(18), dp(8), dp(18), dp(8));
        addBtn.setOnClickListener(v -> pickIso());
        hdr.addView(addBtn);

        page.addView(hdr);

        // Shelf label
        TextView shelfTitle = new TextView(this);
        shelfTitle.setText("My UMD Videos");
        shelfTitle.setTextColor(Color.parseColor("#DCE4F2"));
        shelfTitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        shelfTitle.setTypeface(Typeface.DEFAULT_BOLD);
        LinearLayout.LayoutParams stLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        stLp.leftMargin = dp(28);
        stLp.topMargin = dp(6);
        stLp.bottomMargin = dp(10);
        page.addView(shelfTitle, stLp);

        // Modern horizontal streaming poster shelf
        HorizontalScrollView hsv = new HorizontalScrollView(this);
        hsv.setHorizontalScrollBarEnabled(false);
        hsv.setPadding(dp(24), 0, dp(24), dp(24));
        hsv.setClipToPadding(false);

        LinearLayout shelf = new LinearLayout(this);
        shelf.setOrientation(LinearLayout.HORIZONTAL);
        shelf.setGravity(Gravity.CENTER_VERTICAL);

        for (DiscEntry entry : library) {
            boolean isActive = entry.dirPath.equals(selectedDir);

            LinearLayout cardWrap = new LinearLayout(this);
            cardWrap.setOrientation(LinearLayout.VERTICAL);
            LinearLayout.LayoutParams wlp = new LinearLayout.LayoutParams(dp(264), ViewGroup.LayoutParams.WRAP_CONTENT);
            wlp.leftMargin = dp(8);
            wlp.rightMargin = dp(8);
            cardWrap.setLayoutParams(wlp);

            // 16:9 poster box
            FrameLayout poster = new FrameLayout(this);
            poster.setBackground(roundBg(Color.parseColor("#1E2636"),
                    isActive ? Color.parseColor("#FF56A6FF") : Color.parseColor("#33FFFFFF"), 14));
            clipRounded(poster, 14);
            poster.setElevation(dp(8));

            if (entry.posterFile != null && entry.posterFile.isFile()) {
                Bitmap bm = BitmapFactory.decodeFile(entry.posterFile.getAbsolutePath());
                if (bm != null) {
                    ImageView iv = new ImageView(this);
                    iv.setImageBitmap(bm);
                    iv.setScaleType(ImageView.ScaleType.CENTER_CROP);
                    poster.addView(iv, new FrameLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
                }
            } else {
                TextView ph = new TextView(this);
                ph.setText("UMD");
                ph.setTextColor(COL_ACCENT);
                ph.setTextSize(TypedValue.COMPLEX_UNIT_SP, 26);
                ph.setTypeface(Typeface.DEFAULT_BOLD);
                poster.addView(ph, new FrameLayout.LayoutParams(
                        ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
            }

            // Subtle bottom gradient inside poster for crisp badge readability
            GradientDrawable pg = new GradientDrawable(
                    GradientDrawable.Orientation.BOTTOM_TOP,
                    new int[]{ Color.parseColor("#B0000000"), Color.parseColor("#00000000") });
            View pgv = new View(this);
            pgv.setBackground(pg);
            poster.addView(pgv, new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(52), Gravity.BOTTOM));

            // Catalog ID pill
            TextView badge = new TextView(this);
            badge.setText(isActive ? ("● " + entry.catalogId) : entry.catalogId);
            badge.setTextColor(Color.WHITE);
            badge.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
            badge.setTypeface(Typeface.DEFAULT_BOLD);
            badge.setBackground(roundBg(Color.parseColor(isActive ? "#CC1D4ED8" : "#99000000"), 0, 10));
            badge.setPadding(dp(8), dp(3), dp(8), dp(3));
            FrameLayout.LayoutParams blp = new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                    Gravity.BOTTOM | Gravity.START);
            blp.leftMargin = dp(10);
            blp.bottomMargin = dp(8);
            poster.addView(badge, blp);

            cardWrap.addView(poster, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(148)));

            TextView t = new TextView(this);
            t.setText(entry.title);
            t.setTextColor(COL_TEXT);
            t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
            t.setTypeface(Typeface.DEFAULT_BOLD);
            t.setSingleLine(true);
            t.setEllipsize(TextUtils.TruncateAt.END);
            LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            tlp.topMargin = dp(9);
            cardWrap.addView(t, tlp);

            TextView s = new TextView(this);
            s.setText("UMD Video  •  Hold to delete");
            s.setTextColor(COL_MUTED);
            s.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
            cardWrap.addView(s);

            cardWrap.setOnClickListener(v -> {
                if (loadExtractedDisc(entry.dirPath)) {
                    discMenuReturn = Screen.LIBRARY;
                    currentScreen = Screen.DISC_MENU;
                    activeTab = 0;
                    renderCurrentScreen();
                } else {
                    Toast.makeText(this, "Failed to open " + entry.catalogId, Toast.LENGTH_SHORT).show();
                }
            });
            cardWrap.setOnLongClickListener(v -> {
                confirmDeleteDisc(entry);
                return true;
            });

            shelf.addView(cardWrap);
        }

        hsv.addView(shelf);
        page.addView(hsv, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));

        root.addView(page, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    }

    /* ---- Screen 3: Disc Menu (Playlists / Episodes / Audio / RCO) --------- */

    private String fmtTime(double sec) {
        if (sec < 0) sec = 0;
        int t = (int) sec;
        int h = t / 3600, m = (t % 3600) / 60, s = t % 60;
        if (h > 0) return String.format(Locale.US, "%d:%02d:%02d", h, m, s);
        return String.format(Locale.US, "%02d:%02d", m, s);
    }

    private static final String[] TOM_AND_JERRY_VOL1_EPS = {
        "Flirty Birdy",
        "The Cat Above and the Mouse Below",
        "Jerry's Diary",
        "Cat's Me-Ouch",
        "That's My Pup!",
        "Duel Personality",
        "Guided Mouse-ille",
        "Just Ducky",
        "The Haunted Mouse",
        "Neapolitan Mouse",
        "Jerry-Go-Round",
        "Kitty Foiled",
        "Much Ado About Mousing",
        "Penthouse Mouse"
    };

    private static final String[] HANNAH_MONTANA_BONUS_EPS = {
        "Welcome to the Bungle",
        "You Never Give Me My Money",
        "He Ain't a Hottie, He's My Brother"
    };

    private boolean isHannahMontanaBonus() {
        String id = UmdNative.getDiscId();
        String title = UmdNative.getTitle();
        return (id != null && id.contains("Hannah Montana"))
                || (title != null && title.contains("Hannah Montana"))
                || (selectedDir != null && selectedDir.endsWith("HannahMontana"));
    }

    private boolean hasAudioOrSubsTab() {
        int n = UmdNative.getClipCount();
        for (int i = 0; i < n; i++) {
            String[] aud = UmdNative.getClipAudioTracks(i);
            String[] sub = UmdNative.getClipSubTracks(i);
            if (aud.length > 1 || sub.length > 0) return true;
        }
        return false;
    }

    private boolean hasSplitEpisodesTab() {
        int n = UmdNative.getPlaylistCount();
        for (int i = 0; i < n; i++) {
            if (UmdNative.getPlaylistName(i).contains("_Ep")) return true;
        }
        return false;
    }

    private String prettyPlName(String raw) {
        if (raw.equals("1_Blk")) return "Spacer (Black)";
        if (raw.equals("2_Pre")) return "Opening / Warning";
        if (raw.equals("3_Main")) return "Play Full Feature";
        if (raw.equals("4_tokuten")) return "Bonus Feature (特典)";
        if (raw.equals("5_Still")) return "Still Gallery";
        if (isHannahMontanaBonus()) {
            if (raw.equals("Logo")) return "Hannah Montana: The Movie (Trailer)";
            if (raw.startsWith("Episode")) {
                try {
                    int epNum = Integer.parseInt(raw.substring(7).trim());
                    if (epNum >= 1 && epNum <= HANNAH_MONTANA_BONUS_EPS.length) {
                        return HANNAH_MONTANA_BONUS_EPS[epNum - 1];
                    }
                } catch (NumberFormatException ignored) {}
            }
        }
        int ep = raw.indexOf("_Ep");
        if (ep >= 0) {
            String numStr = raw.substring(ep + 3);
            try {
                int epNum = Integer.parseInt(numStr);
                String discId = UmdNative.getDiscId();
                if ("NFPA-64829".equals(discId) && epNum >= 1 && epNum <= TOM_AND_JERRY_VOL1_EPS.length) {
                    return TOM_AND_JERRY_VOL1_EPS[epNum - 1];
                }
            } catch (NumberFormatException ignored) {}
            return "Episode " + numStr;
        }
        int us = raw.indexOf('_');
        if (us >= 0 && us + 1 < raw.length()) return raw.substring(us + 1);
        return raw;
    }

    private String subCodeForDisplay(String entry, int subIndex) {
        int colon = entry.indexOf(':');
        String code = (colon >= 0) ? entry.substring(colon + 1) : entry;
        /* Some UMD Video releases tag the first Chinese subtitle track as "ja". */
        if (subIndex == 0 && "ja".equals(code)) return "cn";
        return code;
    }

    private String langLabel(String code) {
        switch (code) {
            case "cn":
            case "zh": return "Chinese (CN)";
            case "ja": return "Japanese (JA)";
            case "en": return "English (EN)";
            case "fr": return "French (FR)";
            case "de": return "German (DE)";
            case "es": return "Spanish (ES)";
            default: return code.toUpperCase(Locale.US);
        }
    }

    private String audioLangLabel(String entry) {
        int colon = entry.indexOf(':');
        String code = (colon >= 0) ? entry.substring(colon + 1) : entry;
        return langLabel(code);
    }

    private int subIdOf(String entry) {
        int colon = entry.indexOf(':');
        if (colon < 0) return -1;
        try { return Integer.parseInt(entry.substring(0, colon)); } catch (Exception e) { return -1; }
    }

    private void launchPlayback(int clipIdx, double startSec, double endSec, String label) {
        launchPlayback(clipIdx, startSec, endSec, label, false);
    }

    private void launchPlayback(int clipIdx, double startSec, double endSec, String label, boolean forceWidescreen) {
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
        it.putExtra("endSec", endSec);
        it.putExtra("audioSubId", audioSubId);
        it.putExtra("subSubId", subSubId);
        it.putExtra("label", label);
        it.putExtra("isWidescreen", forceWidescreen);
        startActivity(it);
    }

    private void renderDiscMenuScreen() {
        root.removeAllViews();
        addHeroBackdrop(true);

        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);

        LinearLayout hdr = new LinearLayout(this);
        hdr.setOrientation(LinearLayout.HORIZONTAL);
        hdr.setGravity(Gravity.CENTER_VERTICAL);
        hdr.setBackgroundColor(Color.parseColor("#B00B0F18"));
        hdr.setPadding(dp(24), dp(12), dp(24), dp(12));

        Button backBtn = new Button(this);
        backBtn.setText(discMenuReturn == Screen.LIBRARY ? "← Library" : "← Home");
        backBtn.setAllCaps(false);
        backBtn.setTextColor(COL_TEXT);
        backBtn.setBackground(roundBg(Color.parseColor("#33FFFFFF"), Color.parseColor("#44FFFFFF"), 18));
        backBtn.setPadding(dp(16), dp(8), dp(16), dp(8));
        backBtn.setOnClickListener(v -> {
            currentScreen = discMenuReturn;
            renderCurrentScreen();
        });
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        blp.rightMargin = dp(16);
        hdr.addView(backBtn, blp);

        TextView titleTv = new TextView(this);
        titleTv.setText(UmdNative.getTitle());
        titleTv.setTextColor(COL_TEXT);
        titleTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 19);
        titleTv.setTypeface(Typeface.DEFAULT_BOLD);
        hdr.addView(titleTv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        TextView idBadge = new TextView(this);
        idBadge.setText(UmdNative.getDiscId());
        idBadge.setTextColor(COL_ACCENT);
        idBadge.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        idBadge.setTypeface(Typeface.DEFAULT_BOLD);
        hdr.addView(idBadge);
        page.addView(hdr);

        boolean showEpisodes = hasSplitEpisodesTab();
        boolean showAudioSubs = hasAudioOrSubsTab();
        if (!showEpisodes && activeTab == 1) activeTab = 0;
        if (!showAudioSubs && activeTab == 2) activeTab = 0;

        List<String> tabNames = new ArrayList<>();
        List<Integer> tabIds = new ArrayList<>();
        tabNames.add("Playlists");        tabIds.add(0);
        if (showEpisodes) {
            tabNames.add("Episodes");     tabIds.add(1);
        }
        if (showAudioSubs) {
            tabNames.add("Audio & Subs"); tabIds.add(2);
        }
        tabNames.add("RCO Art");          tabIds.add(3);

        LinearLayout tabs = new LinearLayout(this);
        tabs.setOrientation(LinearLayout.HORIZONTAL);
        tabs.setPadding(dp(24), dp(10), dp(24), dp(8));
        for (int i = 0; i < tabNames.size(); i++) {
            final int ti = tabIds.get(i);
            TextView tv = new TextView(this);
            tv.setText(tabNames.get(i));
            tv.setGravity(Gravity.CENTER);
            tv.setTextColor(COL_TEXT);
            tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            tv.setTypeface(activeTab == ti ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
            tv.setBackground(roundBg(activeTab == ti ? COL_ACCENT : Color.parseColor("#661A2232"),
                    activeTab == ti ? COL_ACCENT : COL_BORDER, 18));
            tv.setPadding(dp(8), dp(9), dp(8), dp(9));
            LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i < tabNames.size() - 1) tlp.rightMargin = dp(8);
            tv.setOnClickListener(v -> {
                activeTab = ti;
                renderCurrentScreen();
            });
            tabs.addView(tv, tlp);
        }
        page.addView(tabs);

        ScrollView sv = new ScrollView(this);
        LinearLayout body = new LinearLayout(this);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(dp(24), dp(4), dp(24), dp(24));

        if (activeTab == 0) {
            int n = UmdNative.getPlaylistCount();
            for (int i = 0; i < n; i++) {
                String raw = UmdNative.getPlaylistName(i);
                if (raw.contains("_Ep") || raw.equals("1_Blk")) continue;
                int ci = UmdNative.getPlaylistClipIndex(i);
                if (ci < 0) continue;
                double dur = UmdNative.getPlaylistDurationSec(i);
                if (dur < 0.5) dur = UmdNative.getClipDurationSec(ci);
                if (isHannahMontanaBonus() && raw.equals("Menu") && dur <= 2.0) continue;
                double start = UmdNative.getPlaylistStartSec(i);
                double end = start + dur;
                String disp = prettyPlName(raw);
                boolean wide = isHannahMontanaBonus() && raw.equals("Logo");
                String subLine;
                if (isHannahMontanaBonus() && raw.equals("Logo")) {
                    subLine = "Theatrical Trailer  •  16:9  •  " + fmtTime(dur);
                } else if (isHannahMontanaBonus() && raw.startsWith("Episode")) {
                    subLine = "Episode " + raw.substring(7).trim() + "  •  " + fmtTime(dur);
                } else {
                    subLine = UmdNative.getClipName(ci) + ".MPS  •  " + fmtTime(dur);
                }
                body.addView(makeRow(disp, subLine,
                        "▶ Play", v -> launchPlayback(ci, start, end, disp, wide)));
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
                double end = (dur > 0.5) ? (start + dur) : UmdNative.getClipDurationSec(ci);
                String disp = prettyPlName(raw);
                int epPos = raw.indexOf("_Ep");
                String epTag = (epPos >= 0) ? ("Episode " + raw.substring(epPos + 3) + "  •  ") : "";
                View row = makeRow(disp,
                        epTag + fmtTime(end - start),
                        "▶", v -> launchPlayback(ci, start, end, disp));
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
                body.addView(makeChoiceRow("Track " + (i + 1) + ": " + audioLangLabel(aud[i]),
                        selAudioIdx == i, v -> {
                            selAudioIdx = ai;
                            renderCurrentScreen();
                        }));
            }

            body.addView(makeSectionHeader("Subtitle Track (PNG)"));
            body.addView(makeChoiceRow("Off", selSubIdx < 0, v -> {
                selSubIdx = -1;
                renderCurrentScreen();
            }));
            for (int i = 0; i < sub.length; i++) {
                final int si = i;
                String code = subCodeForDisplay(sub[i], i);
                body.addView(makeChoiceRow("Sub " + (i + 1) + ": " + langLabel(code),
                        selSubIdx == i, v -> {
                            selSubIdx = si;
                            renderCurrentScreen();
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
                tile.setBackground(roundBg(COL_CARD, COL_BORDER, 10));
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
        row.setBackground(roundBg(COL_CARD, COL_BORDER, 12));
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
                selected ? COL_ACCENT : COL_BORDER, 12));
        tv.setPadding(dp(16), dp(12), dp(16), dp(12));
        tv.setOnClickListener(onClick);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(8);
        tv.setLayoutParams(lp);
        return tv;
    }
}
