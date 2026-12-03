package org.slrr.vm;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.FileWriter;
import java.util.ArrayList;
import java.util.List;

/**
 * The launcher.
 *
 * It does three things: find out where the game is, decide what to run, and
 * write that down somewhere the native side can read it. It deliberately
 * does not pass anything through the Intent - the game is a NativeActivity
 * and reading Intent extras from C++ means JNI calls for no gain, so the
 * configuration goes into launch.cfg in the app's external files directory
 * and androidmain.cpp picks it up.
 *
 * The last run's output is read back from the same place, so a failed launch
 * explains itself here instead of only in logcat.
 */
public class LauncherActivity extends Activity {

    private static final String PREFS = "slrr";
    private static final String KEY_DIR = "gameDir";
    private static final String KEY_MODE = "mode";
    private static final String KEY_PIC = "picture";
    private static final String KEY_ENV = "env";

    // What to run. The first element is what the native command line calls it.
    private static final String[][] MODES = {
        { "engine",    "Full game",    "The whole game; the screen is the mouse" },
        { "drive",     "Free drive",   "Pick a car and drive the city" },
        { "quickrace", "Quick race",   "The menu's own quick-race path" },
        { "demo",      "Attract demo", "What the game does when left alone" },
        { "selftest",  "Self test",    "Draw one frame twice and compare GPU vs reference" },
    };

    // The picture: the game's frame at its own shape with bars at the sides, or stretched over the
    // whole screen. (The game draws at the resolution in its own video options either way; the
    // window is the screen's size, and putting the frame in it is one copy on the GPU.)
    private static final String[] PICTURES = {
        "Correct aspect ratio (bars at the sides)",
        "Stretched to fill the screen",
    };
    // the size the host's own modes (--play, the self test) render at
    private static final String[] HOST_SIZE = { "854", "480" };

    private SharedPreferences prefs;
    private File gameDir;
    private int modeIdx = 0, picIdx = 0;

    private TextView dirPath, dirStatus, logView;
    private Button copyBtn;
    private volatile boolean copying = false;
    private Button launchBtn;
    private LinearLayout permCard;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);

        String saved = prefs.getString(KEY_DIR, null);
        if (saved != null) gameDir = new File(saved);
        if (gameDir == null) gameDir = defaultDir();
        modeIdx = prefs.getInt(KEY_MODE, 0);
        picIdx = prefs.getInt(KEY_PIC, 0);

        setContentView(buildUi());
        refresh();
    }

    @Override
    protected void onResume() {
        super.onResume();
        refresh();
        loadLog();
    }

    // ---------------------------------------------------------------- UI

    private View buildUi() {
        final int pad = Ui.dp(this, 16);

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Ui.BG);
        scroll.setFillViewport(true);

        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(pad, pad, pad, pad);
        scroll.addView(col);

        TextView title = new TextView(this);
        title.setText("SLRR");
        title.setTextColor(Ui.TEXT);
        title.setTextSize(30);
        title.setLetterSpacing(0.18f);
        col.addView(title);

        TextView sub = new TextView(this);
        sub.setText("x64 host — arm64 native build");
        sub.setTextColor(Ui.DIM);
        sub.setTextSize(13);
        sub.setPadding(0, Ui.dp(this, 2), 0, 0);
        col.addView(sub);

        // ---- the game folder
        LinearLayout dirCard = Ui.card(this);
        dirCard.addView(Ui.label(this, "Game folder"));

        dirPath = Ui.body(this, "");
        dirPath.setPadding(0, Ui.dp(this, 6), 0, 0);
        dirPath.setTextSize(13);
        dirCard.addView(dirPath);

        dirStatus = Ui.body(this, "");
        dirStatus.setTextSize(13);
        dirStatus.setPadding(0, Ui.dp(this, 4), 0, 0);
        dirCard.addView(dirStatus);

        LinearLayout dirBtns = new LinearLayout(this);
        dirBtns.setOrientation(LinearLayout.HORIZONTAL);
        dirBtns.setLayoutParams(Ui.rowSpace(this, 12));

        Button browse = Ui.button(this, "Browse…", false);
        browse.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                new DirPicker(LauncherActivity.this, gameDir, new DirPicker.OnPicked() {
                    @Override public void picked(File dir) {
                        gameDir = dir;
                        prefs.edit().putString(KEY_DIR, dir.getAbsolutePath()).apply();
                        refresh();
                    }
                }).show();
            }
        });
        LinearLayout.LayoutParams bp = Ui.weighted();
        bp.rightMargin = Ui.dp(this, 8);
        dirBtns.addView(browse, bp);

        Button useApp = Ui.button(this, "App folder", false);
        useApp.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                gameDir = defaultDir();
                prefs.edit().putString(KEY_DIR, gameDir.getAbsolutePath()).apply();
                refresh();
            }
        });
        dirBtns.addView(useApp, Ui.weighted());
        dirCard.addView(dirBtns);

        // A game folder outside the app's own goes through Android's shared-storage layer, where
        // every file open costs milliseconds (and the game opens thousands while loading). The
        // app folder does not; this copies the game there and uses the copy.
        copyBtn = Ui.button(this, "Copy the game into the app folder (much faster loading)", false);
        copyBtn.setLayoutParams(Ui.rowSpace(this, 8));
        copyBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { copyIntoApp(); }
        });
        dirCard.addView(copyBtn);

        TextView pushHint = new TextView(this);
        pushHint.setTextColor(Ui.DIM);
        pushHint.setTextSize(11);
        pushHint.setPadding(0, Ui.dp(this, 10), 0, 0);
        pushHint.setText("“App folder” is " + defaultDir().getAbsolutePath()
                + " — it needs no permission, adb push writes there directly, and the game loads "
                + "much faster from it. Uninstalling the app deletes it, saves included.");
        dirCard.addView(pushHint);

        col.addView(dirCard, Ui.rowSpace(this, 18));

        // ---- all-files access. Always built, shown only while it is
        // actually needed, so granting it and coming back makes the card go
        // away instead of lingering until the app is restarted.
        {
            permCard = Ui.card(this);
            permCard.addView(Ui.label(this, "Permission"));
            TextView why = Ui.body(this,
                    "To read the game from anywhere other than the app folder, "
                  + "Android needs All files access. The host opens these files "
                  + "directly, tens of thousands of times during a load, so the "
                  + "document picker is not an option.");
            why.setTextSize(13);
            why.setPadding(0, Ui.dp(this, 6), 0, 0);
            permCard.addView(why);
            Button grant = Ui.button(this, "Grant All files access", false);
            grant.setLayoutParams(Ui.rowSpace(this, 12));
            grant.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) { askAllFiles(); }
            });
            permCard.addView(grant);
            col.addView(permCard, Ui.rowSpace(this, 12));
        }

        // ---- what to run
        LinearLayout runCard = Ui.card(this);
        runCard.addView(Ui.label(this, "What to run"));

        List<String> modeNames = new ArrayList<>();
        for (String[] m : MODES) modeNames.add(m[1] + "  —  " + m[2]);
        Spinner modeSpin = spinner(modeNames, modeIdx, new OnPick() {
            @Override public void pick(int i) {
                modeIdx = i;
                prefs.edit().putInt(KEY_MODE, i).apply();
            }
        });
        modeSpin.setLayoutParams(Ui.rowSpace(this, 6));
        runCard.addView(modeSpin);

        TextView resLabel = Ui.label(this, "Picture");
        resLabel.setPadding(0, Ui.dp(this, 14), 0, 0);
        runCard.addView(resLabel);

        List<String> picNames = new ArrayList<>();
        for (String p : PICTURES) picNames.add(p);
        Spinner resSpin = spinner(picNames, picIdx, new OnPick() {
            @Override public void pick(int i) {
                picIdx = i;
                prefs.edit().putInt(KEY_PIC, i).apply();
            }
        });
        resSpin.setLayoutParams(Ui.rowSpace(this, 6));
        runCard.addView(resSpin);

        TextView resHint = new TextView(this);
        resHint.setTextColor(Ui.DIM);
        resHint.setTextSize(11);
        resHint.setPadding(0, Ui.dp(this, 10), 0, 0);
        resHint.setText("The game draws at the resolution in its own video options "
                      + "(lower is faster); this only says how that fills the screen.");
        runCard.addView(resHint);

        // Advanced: switches for testing, NAME=VALUE separated by spaces (into launch.cfg as env=)
        TextView envLabel = Ui.label(this, "Advanced (test switches, NAME=VALUE …)");
        envLabel.setPadding(0, Ui.dp(this, 14), 0, 0);
        runCard.addView(envLabel);
        final android.widget.EditText envEdit = new android.widget.EditText(this);
        envEdit.setSingleLine(true);
        envEdit.setTextSize(13);
        envEdit.setTextColor(0xFFFFFFFF);
        envEdit.setHint("empty: none");
        envEdit.setText(prefs.getString(KEY_ENV, ""));
        envEdit.addTextChangedListener(new android.text.TextWatcher() {
            @Override public void beforeTextChanged(CharSequence c, int a, int b, int d) {}
            @Override public void onTextChanged(CharSequence c, int a, int b, int d) {}
            @Override public void afterTextChanged(android.text.Editable e) { prefs.edit().putString(KEY_ENV, e.toString()).apply(); }
        });
        runCard.addView(envEdit);

        col.addView(runCard, Ui.rowSpace(this, 12));

        // ---- go
        launchBtn = Ui.button(this, "Launch", true);
        launchBtn.setTextSize(18);
        launchBtn.setPadding(0, Ui.dp(this, 16), 0, Ui.dp(this, 16));
        launchBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { launch(); }
        });
        col.addView(launchBtn, Ui.rowSpace(this, 18));

        // ---- the last run said this
        LinearLayout logCard = Ui.card(this);
        LinearLayout logHead = new LinearLayout(this);
        logHead.setOrientation(LinearLayout.HORIZONTAL);
        logHead.setGravity(Gravity.CENTER_VERTICAL);
        TextView lh = Ui.label(this, "Last run");
        logHead.addView(lh, Ui.weighted());
        Button clear = Ui.button(this, "Clear", false);
        clear.setTextSize(12);
        clear.setPadding(Ui.dp(this, 12), Ui.dp(this, 4), Ui.dp(this, 12), Ui.dp(this, 4));
        clear.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                logFile().delete();
                loadLog();
            }
        });
        logHead.addView(clear);
        logCard.addView(logHead);

        // Android 11 and later keep Android/data out of reach of file managers, so the log is
        // handed out from here: shared to any app, copied, or saved in Downloads.
        LinearLayout logBtns = new LinearLayout(this);
        logBtns.setOrientation(LinearLayout.HORIZONTAL);
        logBtns.setLayoutParams(Ui.rowSpace(this, 8));
        Button share = Ui.button(this, "Share", false);
        share.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { shareLog(); }
        });
        Button copy = Ui.button(this, "Copy", false);
        copy.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { copyLog(); }
        });
        Button save = Ui.button(this, "Save to Downloads", false);
        save.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { saveLog(); }
        });
        LinearLayout.LayoutParams lb = Ui.weighted();
        lb.rightMargin = Ui.dp(this, 8);
        logBtns.addView(share, lb);
        LinearLayout.LayoutParams lb2 = Ui.weighted();
        lb2.rightMargin = Ui.dp(this, 8);
        logBtns.addView(copy, lb2);
        logBtns.addView(save, Ui.weighted());
        logCard.addView(logBtns);

        logView = new TextView(this);
        logView.setTextColor(Ui.DIM);
        logView.setTextSize(11);
        logView.setTypeface(android.graphics.Typeface.MONOSPACE);
        logView.setPadding(0, Ui.dp(this, 8), 0, 0);
        logCard.addView(logView);
        col.addView(logCard, Ui.rowSpace(this, 12));

        TextView foot = new TextView(this);
        foot.setTextColor(Ui.DIM);
        foot.setTextSize(11);
        foot.setPadding(0, Ui.dp(this, 16), 0, 0);
        foot.setText("Full game: the screen is the mouse. Tap to click, drag to drag, a second "
                   + "finger is the right button, pinch is the wheel. Three fingers switch to the "
                   + "driving zones (steer left, throttle and brake right) and back; four show the "
                   + "keyboard; Back is Escape. A gamepad or keyboard works too.\n\n"
                   + "adb logcat -s slrr   for the full output while it runs.");
        col.addView(foot);

        return scroll;
    }

    private interface OnPick { void pick(int i); }

    private Spinner spinner(List<String> items, int sel, final OnPick cb) {
        Spinner sp = new Spinner(this);
        ArrayAdapter<String> ad = new ArrayAdapter<String>(
                this, android.R.layout.simple_spinner_item, items) {
            @Override public View getView(int p, View c, ViewGroup g) {
                TextView t = (TextView) super.getView(p, c, g);
                t.setTextColor(Ui.TEXT);
                t.setTextSize(15);
                return t;
            }
        };
        ad.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        sp.setAdapter(ad);
        if (sel >= 0 && sel < items.size()) sp.setSelection(sel);
        sp.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int i, long id) {
                cb.pick(i);
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });
        return sp;
    }

    // ------------------------------------------------------------ state

    private File defaultDir() {
        File ext = getExternalFilesDir(null);
        return new File(ext != null ? ext : getFilesDir(), "slrr");
    }

    private File cfgFile() {
        File ext = getExternalFilesDir(null);
        return new File(ext != null ? ext : getFilesDir(), "launch.cfg");
    }

    // ----------------------------------------------------------- the log, handed out

    /** The log's last maxBytes (all of it when shorter), or null when there is none. */
    private String logText(int maxBytes) {
        File f = logFile();
        if (!f.isFile() || f.length() == 0) return null;
        java.io.RandomAccessFile raf = null;
        try {
            raf = new java.io.RandomAccessFile(f, "r");
            long len = raf.length();
            int want = (int) Math.min(len, (long) maxBytes);
            raf.seek(len - want);
            byte[] b = new byte[want];
            raf.readFully(b);
            String t = new String(b, "UTF-8");
            return want < len ? "[... the first " + (len - want) + " bytes left out]\n" + t : t;
        } catch (Exception e) {
            return null;
        } finally {
            try { if (raf != null) raf.close(); } catch (Exception ignored) {}
        }
    }

    private void shareLog() {
        // as text: a file would need a content provider, and the log is text anyway
        // (the last 200 KB: an Intent is limited to about 1 MB)
        String t = logText(200 * 1024);
        if (t == null) { Toast.makeText(this, "There is no log yet", Toast.LENGTH_SHORT).show(); return; }
        Intent i = new Intent(Intent.ACTION_SEND);
        i.setType("text/plain");
        i.putExtra(Intent.EXTRA_SUBJECT, "SLRR log");
        i.putExtra(Intent.EXTRA_TEXT, t);
        startActivity(Intent.createChooser(i, "Share the log"));
    }

    private void copyLog() {
        String t = logText(512 * 1024);
        if (t == null) { Toast.makeText(this, "There is no log yet", Toast.LENGTH_SHORT).show(); return; }
        android.content.ClipboardManager cm =
                (android.content.ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
        cm.setPrimaryClip(android.content.ClipData.newPlainText("SLRR log", t));
        Toast.makeText(this, "Log copied", Toast.LENGTH_SHORT).show();
    }

    private void saveLog() {
        File f = logFile();
        if (!f.isFile()) { Toast.makeText(this, "There is no log yet", Toast.LENGTH_SHORT).show(); return; }
        String name = "slrr-log-" + new java.text.SimpleDateFormat("yyyyMMdd-HHmmss", java.util.Locale.US)
                .format(new java.util.Date()) + ".txt";
        java.io.InputStream in = null;
        java.io.OutputStream out = null;
        try {
            in = new java.io.FileInputStream(f);
            if (Build.VERSION.SDK_INT >= 29) {
                // the Downloads collection: no permission needed
                android.content.ContentValues cv = new android.content.ContentValues();
                cv.put(android.provider.MediaStore.MediaColumns.DISPLAY_NAME, name);
                cv.put(android.provider.MediaStore.MediaColumns.MIME_TYPE, "text/plain");
                Uri u = getContentResolver().insert(android.provider.MediaStore.Downloads.EXTERNAL_CONTENT_URI, cv);
                if (u == null) throw new java.io.IOException("Downloads refused the file");
                out = getContentResolver().openOutputStream(u);
            } else {
                File d = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
                d.mkdirs();
                out = new java.io.FileOutputStream(new File(d, name));
            }
            byte[] b = new byte[65536];
            int n;
            while ((n = in.read(b)) > 0) out.write(b, 0, n);
            Toast.makeText(this, "Saved to Downloads as " + name, Toast.LENGTH_LONG).show();
        } catch (Exception e) {
            Toast.makeText(this, "Could not save: " + e.getMessage(), Toast.LENGTH_LONG).show();
        } finally {
            try { if (in != null) in.close(); } catch (Exception ignored) {}
            try { if (out != null) out.close(); } catch (Exception ignored) {}
        }
    }

    private File logFile() {
        File ext = getExternalFilesDir(null);
        return new File(ext != null ? ext : getFilesDir(), "last-run.log");
    }

    private boolean needsAllFiles() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return false;
        return !Environment.isExternalStorageManager();
    }

    private void askAllFiles() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return;
        try {
            Intent i = new Intent(
                    Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:" + getPackageName()));
            startActivity(i);
        } catch (Exception e) {
            startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
        }
    }

    /** Copies the chosen game folder into the app folder (files already there with the same size
     *  are kept: a copy that was stopped goes on where it was), then uses the copy. */
    private void copyIntoApp() {
        if (copying || gameDir == null) return;
        final File from = gameDir, to = defaultDir();
        if (from.getAbsolutePath().equals(to.getAbsolutePath())) return;
        if (to.getAbsolutePath().startsWith(from.getAbsolutePath() + "/")) {   // (it would copy itself)
            Toast.makeText(this, "The app folder is inside that folder; pick the game's own folder", Toast.LENGTH_LONG).show();
            return;
        }
        copying = true;
        copyBtn.setEnabled(false);
        launchBtn.setEnabled(false);
        dirStatus.setTextColor(Ui.DIM);
        dirStatus.setText("Copying…");
        new Thread(new Runnable() {
            long files = 0, bytes = 0, lastShown = 0, failed = 0;
            final List<String> errors = new ArrayList<>();
            void show(final String t) {
                runOnUiThread(new Runnable() { @Override public void run() { dirStatus.setText(t); } });
            }
            void fail(File f, Exception e) {
                failed++;
                if (errors.size() < 20) errors.add(f.getAbsolutePath() + ": " + e);
            }
            void copyTree(File src, File dst) {
                if (src.isDirectory()) {
                    if (!dst.isDirectory() && !dst.mkdirs()) { fail(dst, new java.io.IOException("could not make the folder")); return; }
                    File[] kids = src.listFiles();
                    if (kids == null) { fail(src, new java.io.IOException("could not list the folder")); return; }
                    for (File k : kids) copyTree(k, new File(dst, k.getName()));
                    return;
                }
                try {
                    if (!(dst.isFile() && dst.length() == src.length())) {
                        java.io.FileInputStream in = new java.io.FileInputStream(src);
                        try {
                            java.io.FileOutputStream out = new java.io.FileOutputStream(dst);
                            try {
                                byte[] buf = new byte[1 << 20];
                                int n;
                                while ((n = in.read(buf)) > 0) { out.write(buf, 0, n); bytes += n; }
                            } finally { out.close(); }
                        } finally { in.close(); }
                    } else bytes += src.length();
                    files++;
                } catch (Exception e) {
                    fail(src, e);
                }
                long now = System.currentTimeMillis();
                if (now - lastShown > 250) { lastShown = now; show("Copying… " + files + " files, " + (bytes >> 20) + " MB" + (failed > 0 ? ", " + failed + " failed" : "")); }
            }
            @Override public void run() {
                try { copyTree(from, to); } catch (Throwable e) { failed++; errors.add("stopped: " + e); }
                // the report, in the launcher's log (Share sends it)
                StringBuilder rep = new StringBuilder();
                rep.append("[copy] ").append(from.getAbsolutePath()).append(" -> ").append(to.getAbsolutePath()).append('\n');
                rep.append("[copy] ").append(files).append(" files, ").append(bytes >> 20).append(" MB copied; ").append(failed).append(" failed\n");
                for (String e : errors) rep.append("[copy] ").append(e).append('\n');
                try {
                    java.io.FileWriter w = new java.io.FileWriter(new File(to.getParentFile(), "last-run.log"), false);
                    w.write(rep.toString()); w.close();
                } catch (Exception ignored) {}
                final long f = files, b = bytes, nf = failed;
                final String first = errors.isEmpty() ? "" : errors.get(0);
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        copying = false;
                        if (nf == 0) {
                            gameDir = to;
                            prefs.edit().putString(KEY_DIR, to.getAbsolutePath()).apply();
                            Toast.makeText(LauncherActivity.this, "Copied " + f + " files (" + (b >> 20) + " MB). The game now runs from the app folder.", Toast.LENGTH_LONG).show();
                            refresh();
                        } else {
                            refresh();
                            dirStatus.setTextColor(Ui.BAD);
                            dirStatus.setText("The copy did not finish: " + nf + " failed (" + f + " copied). The first: " + first
                                            + "  (all of it is in the log below: Share)");
                        }
                        loadLog();
                    }
                });
            }
        }).start();
    }

    private void refresh() {
        if (dirPath == null) return;
        if (permCard != null)
            permCard.setVisibility(needsAllFiles() ? View.VISIBLE : View.GONE);
        dirPath.setText(gameDir == null ? "—" : gameDir.getAbsolutePath());
        String status = GameDir.describe(gameDir);
        boolean ok = GameDir.looksRight(gameDir);
        if (!copying) {
            dirStatus.setText(status);
            dirStatus.setTextColor(ok ? Ui.GOOD : Ui.BAD);
        }
        if (copyBtn != null) {
            boolean inApp = gameDir != null && gameDir.getAbsolutePath().equals(defaultDir().getAbsolutePath());
            copyBtn.setVisibility(ok && !inApp ? View.VISIBLE : View.GONE);
            copyBtn.setEnabled(!copying);
        }
        if (launchBtn != null) {
            launchBtn.setEnabled(ok);
            launchBtn.setAlpha(ok ? 1f : 0.45f);
        }
    }

    private void loadLog() {
        if (logView == null) return;
        File f = logFile();
        if (!f.isFile()) {
            logView.setText("Nothing yet.");
            return;
        }
        // The tail is what matters: a load prints a few hundred lines and the
        // interesting one is always the last.
        List<String> lines = new ArrayList<>();
        BufferedReader r = null;
        try {
            r = new BufferedReader(new FileReader(f));
            String s;
            while ((s = r.readLine()) != null) {
                lines.add(s);
                if (lines.size() > 400) lines.remove(0);
            }
        } catch (Exception e) {
            logView.setText("Could not read the log: " + e);
            return;
        } finally {
            try { if (r != null) r.close(); } catch (Exception ignored) {}
        }
        int from = Math.max(0, lines.size() - 60);
        StringBuilder sb = new StringBuilder();
        for (int i = from; i < lines.size(); i++) sb.append(lines.get(i)).append('\n');
        logView.setText(sb.length() == 0 ? "Nothing yet." : sb.toString());
    }

    // ----------------------------------------------------------- launch

    private void launch() {
        if (!GameDir.looksRight(gameDir)) {
            Toast.makeText(this, "That folder has no system.rpk in it",
                    Toast.LENGTH_LONG).show();
            return;
        }
        String[] mode = MODES[clamp(modeIdx, MODES.length)];
        String[] size = HOST_SIZE;

        StringBuilder args = new StringBuilder();
        if ("selftest".equals(mode[0])) {
            // The best single diagnostic for a device nobody has run this on.
            // It draws the same frame twice - once with the software
            // rasteriser, which is the reference renderer, and once on this
            // phone's GPU - and prints how far apart they are. That answers
            // in one run whether the driver takes the game's compressed
            // textures, whether the shader behaves, and whether the whole
            // thing loads at all. Both PNGs land next to the log.
            File dir = getExternalFilesDir(null);
            args.append("--view city.rpk ")
                .append(new File(dir, "selftest-reference.png").getAbsolutePath())
                .append(" street night size ").append(size[0]).append(' ').append(size[1])
                .append(" glowgain 0 gl ")
                .append(new File(dir, "selftest-gpu.png").getAbsolutePath());
        } else if ("engine".equals(mode[0])) {
            // The translated original game. Touch: a finger is the mouse (tap to click; moving it
            // swings the camera round, as a right-button drag; held still first, it drags), a
            // second finger the right button, a pinch the wheel; three fingers switch to the
            // driving zones and back, four show the keyboard; Back is Escape.
            if (!new File(gameDir, "Slrr_GI.exe").isFile()) {
                Toast.makeText(this, "The full game needs Slrr_GI.exe in that folder",
                        Toast.LENGTH_LONG).show();
                return;
            }
            // the window: the screen's own size in landscape (at most 1080 high)
            android.util.DisplayMetrics dm = new android.util.DisplayMetrics();
            getWindowManager().getDefaultDisplay().getRealMetrics(dm);
            int sw = Math.max(dm.widthPixels, dm.heightPixels), sh = Math.min(dm.widthPixels, dm.heightPixels);
            if (sh > 1080) { sw = sw * 1080 / sh; sh = 1080; }
            if (sw <= 0 || sh <= 0) { sw = 1280; sh = 720; }
            args.append("--engine size ").append(sw).append(' ').append(sh);
            if (clamp(picIdx, PICTURES.length) == 1) args.append(" stretch");
        } else {
            args.append("--play ").append(mode[0]).append(" hw size ")
                .append(size[0]).append(' ').append(size[1]);
        }

        StringBuilder cfg = new StringBuilder();
        cfg.append("# written by the launcher; edit freely, it is read as-is\n");
        cfg.append("root=").append(gameDir.getAbsolutePath()).append('\n');
        cfg.append("args=").append(args).append('\n');
        for (String kv : prefs.getString(KEY_ENV, "").trim().split("\\s+"))
            if (kv.indexOf('=') > 0) cfg.append("env=").append(kv).append('\n');

        FileWriter w = null;
        try {
            w = new FileWriter(cfgFile(), false);
            w.write(cfg.toString());
        } catch (Exception e) {
            Toast.makeText(this, "Could not write launch.cfg: " + e,
                    Toast.LENGTH_LONG).show();
            return;
        } finally {
            try { if (w != null) w.close(); } catch (Exception ignored) {}
        }

        logFile().delete();
        startActivity(new Intent(this, GameActivity.class));
    }

    private static int clamp(int i, int n) { return i < 0 || i >= n ? 0 : i; }
}
