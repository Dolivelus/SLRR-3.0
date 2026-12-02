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
    private static final String KEY_RES = "res";

    // What to run. The first element is what the native command line calls it.
    private static final String[][] MODES = {
        { "engine",    "Full game",    "The whole game; the screen is the mouse" },
        { "drive",     "Free drive",   "Pick a car and drive the city" },
        { "quickrace", "Quick race",   "The menu's own quick-race path" },
        { "demo",      "Attract demo", "What the game does when left alone" },
        { "selftest",  "Self test",    "Draw one frame twice and compare GPU vs reference" },
    };

    // Render size. The panel is scaled up by the compositor, so these cost
    // what they say and look better than they sound.
    private static final String[][] SIZES = {
        { "640",  "360",  "640 x 360   (fastest)" },
        { "854",  "480",  "854 x 480" },
        { "960",  "540",  "960 x 540" },
        { "1280", "720",  "1280 x 720  (heaviest)" },
    };

    private SharedPreferences prefs;
    private File gameDir;
    private int modeIdx = 0, resIdx = 0;

    private TextView dirPath, dirStatus, logView;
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
        resIdx = prefs.getInt(KEY_RES, 0);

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

        TextView pushHint = new TextView(this);
        pushHint.setTextColor(Ui.DIM);
        pushHint.setTextSize(11);
        pushHint.setPadding(0, Ui.dp(this, 10), 0, 0);
        pushHint.setText("“App folder” is " + defaultDir().getAbsolutePath()
                + " — it needs no permission, and adb push writes there directly.");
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

        TextView resLabel = Ui.label(this, "Render size");
        resLabel.setPadding(0, Ui.dp(this, 14), 0, 0);
        runCard.addView(resLabel);

        List<String> resNames = new ArrayList<>();
        for (String[] r : SIZES) resNames.add(r[2]);
        Spinner resSpin = spinner(resNames, resIdx, new OnPick() {
            @Override public void pick(int i) {
                resIdx = i;
                prefs.edit().putInt(KEY_RES, i).apply();
            }
        });
        resSpin.setLayoutParams(Ui.rowSpace(this, 6));
        runCard.addView(resSpin);

        TextView resHint = new TextView(this);
        resHint.setTextColor(Ui.DIM);
        resHint.setTextSize(11);
        resHint.setPadding(0, Ui.dp(this, 10), 0, 0);
        resHint.setText("The game renders at this size and the display scales it up. "
                      + "Lower is not blurrier by much and is a lot faster.");
        runCard.addView(resHint);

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
        foot.setText("Steering on the left, throttle and brake on the right, "
                   + "handbrake in the middle, gears and camera in the corners. "
                   + "A gamepad or keyboard works too.\n\n"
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

    private void refresh() {
        if (dirPath == null) return;
        if (permCard != null)
            permCard.setVisibility(needsAllFiles() ? View.VISIBLE : View.GONE);
        dirPath.setText(gameDir == null ? "—" : gameDir.getAbsolutePath());
        String status = GameDir.describe(gameDir);
        boolean ok = GameDir.looksRight(gameDir);
        dirStatus.setText(status);
        dirStatus.setTextColor(ok ? Ui.GOOD : Ui.BAD);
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
        String[] size = SIZES[clamp(resIdx, SIZES.length)];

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
            // The translated original game. Touch: a finger is the mouse (tap to click, drag to
            // drag), a second finger the right button, a pinch the wheel; three fingers switch to
            // the driving zones and back, four show the keyboard; Back is Escape.
            if (!new File(gameDir, "Slrr_GI.exe").isFile()) {
                Toast.makeText(this, "The full game needs Slrr_GI.exe in that folder",
                        Toast.LENGTH_LONG).show();
                return;
            }
            args.append("--engine size ").append(size[0]).append(' ').append(size[1]);
        } else {
            args.append("--play ").append(mode[0]).append(" hw size ")
                .append(size[0]).append(' ').append(size[1]);
        }

        StringBuilder cfg = new StringBuilder();
        cfg.append("# written by the launcher; edit freely, it is read as-is\n");
        cfg.append("root=").append(gameDir.getAbsolutePath()).append('\n');
        cfg.append("args=").append(args).append('\n');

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
