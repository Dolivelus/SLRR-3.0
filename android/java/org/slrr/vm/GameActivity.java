package org.slrr.vm;

import android.app.NativeActivity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;
import android.content.Context;
import android.text.InputType;
import android.view.KeyEvent;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;

import java.io.File;
import java.io.RandomAccessFile;

/**
 * The game. Everything below this is C++: NativeActivity hands the window to
 * android_main() in androidmain.cpp and gets out of the way.
 *
 * Two things live here that the native side cannot do for itself.
 *
 * A LOADING OVERLAY. Reading sixteen packs and turning the city into batches
 * takes six seconds on a warm desktop and minutes on a phone reading through
 * Android's storage emulation, and none of it can draw anything, because the
 * renderer does not exist yet. Without this the screen is black for the whole
 * load and a run that died looks exactly like a run that is working. The
 * overlay tails the native side's own log, so what it shows is the host's
 * real progress and not an animation pretending to be one.
 *
 * FULL SCREEN, LATE. Going immersive before the game is drawing is what left
 * the system UI wedged: the activity takes the window, hides the navigation
 * bars, and then spends minutes loading without ever presenting a frame, so
 * there is nothing to come back to and nothing responding to a swipe. Now the
 * overlay is an ordinary window with the bars where they belong, and full
 * screen is entered only once a frame has actually reached the display.
 */
public class GameActivity extends NativeActivity {

    private LinearLayout overlay;
    private TextView statusLine, elapsedLine, hintLine;
    private Handler handler;
    private long startedAt;
    private boolean running = false;
    private long lastLogSize = -1;
    private KeyboardView keyboardView;

    /**
     * What the on-screen keyboard types into. NativeActivity's own view offers the keyboard no
     * input connection, so on current Android ANativeActivity_showSoftInput shows nothing. This
     * view does: a plain connection that turns typed text into key events, which reach the game
     * through the activity's input queue like a hardware keyboard's (the name box, cheat words).
     */
    static final class KeyboardView extends View {
        KeyboardView(Context c) { super(c); setFocusable(true); setFocusableInTouchMode(true); }
        @Override public boolean onCheckIsTextEditor() { return true; }
        @Override public InputConnection onCreateInputConnection(EditorInfo o) {
            o.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
                        | InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD;   // (no predictions holding the text back)
            o.imeOptions = EditorInfo.IME_FLAG_NO_FULLSCREEN | EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_ACTION_DONE;
            return new BaseInputConnection(this, false) {
                private void key(int code) {
                    sendKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, code));
                    sendKeyEvent(new KeyEvent(KeyEvent.ACTION_UP, code));
                }
                // (Backspace and Enter come as these from most keyboards, not as keys)
                @Override public boolean deleteSurroundingText(int before, int after) {
                    for (int i = 0; i < Math.max(1, before); i++) key(KeyEvent.KEYCODE_DEL);
                    return true;
                }
                @Override public boolean performEditorAction(int action) { key(KeyEvent.KEYCODE_ENTER); return true; }
                // typed text as one key press per character (the game reads keys, and a whole
                // string at once arrives as a single "multiple" event it cannot use)
                @Override public boolean commitText(CharSequence text, int newCursorPosition) {
                    android.view.KeyCharacterMap km = android.view.KeyCharacterMap.load(android.view.KeyCharacterMap.VIRTUAL_KEYBOARD);
                    for (int i = 0; i < text.length(); i++) {
                        KeyEvent[] evs = km.getEvents(new char[] { text.charAt(i) });
                        if (evs != null) for (KeyEvent e : evs) sendKeyEvent(e);
                    }
                    return true;
                }
                @Override public boolean setComposingText(CharSequence text, int newCursorPosition) { return true; }
            };
        }
    }

    /** Called from the native side (the four-finger tap): show or hide the keyboard. */
    public void setKeyboard(final boolean show) {
        runOnUiThread(new Runnable() {
            @Override public void run() {
                InputMethodManager imm = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
                if (imm == null || keyboardView == null) return;
                if (show) {
                    keyboardView.requestFocus();
                    imm.showSoftInput(keyboardView, InputMethodManager.SHOW_IMPLICIT);
                } else {
                    imm.hideSoftInputFromWindow(keyboardView.getWindowToken(), 0);
                }
            }
        });
    }

    @Override
    protected void onCreate(Bundle state) {
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON | WindowManager.LayoutParams.FLAG_FULLSCREEN);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            // The window over the whole panel, the camera's cut-out included, from the start. Set
            // only later (goImmersive), the picture sat 64 px in from the panel's edge, and Delo's
            // catalog taps (#9) were taken about 5% to the right of the finger: consistent with
            // touches measured from the panel's edge and the picture from the window's (not yet
            // confirmed on the phone; [touch] lines in the log say). The bars cover the cut-out.
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }
        super.onCreate(state);

        startedAt = System.currentTimeMillis();
        handler = new Handler(Looper.getMainLooper());
        addContentView(buildOverlay(), new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
        handler.post(poll);
        keyboardView = new KeyboardView(this);
        addContentView(keyboardView, new ViewGroup.LayoutParams(1, 1));
    }

    @Override
    protected void onDestroy() {
        if (handler != null) handler.removeCallbacks(poll);
        super.onDestroy();
        // End the process, now that Android has taken the window back and
        // restored the system bars. The host is full of statics - the loaded
        // corpus, the texture cache, the scheduler - and a second launch into
        // the same process would inherit all of them. Doing this from the
        // native side instead killed the process while it still owned a
        // full-screen window, which is what left the system UI unreachable.
        new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
            @Override public void run() {
                android.os.Process.killProcess(android.os.Process.myPid());
            }
        }, 250);
    }

    private View buildOverlay() {
        int pad = Ui.dp(this, 24);
        overlay = new LinearLayout(this);
        overlay.setOrientation(LinearLayout.VERTICAL);
        overlay.setGravity(Gravity.CENTER);
        overlay.setBackgroundColor(Ui.BG);
        overlay.setPadding(pad, pad, pad, pad);
        // Swallow touches so a stray thumb during a long load does not reach
        // the game underneath and start it steering.
        overlay.setClickable(true);

        TextView title = new TextView(this);
        title.setText("Loading");
        title.setTextColor(Ui.TEXT);
        title.setTextSize(24);
        title.setLetterSpacing(0.12f);
        overlay.addView(title);

        ProgressBar bar = new ProgressBar(this);
        bar.setIndeterminate(true);
        LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(
                Ui.dp(this, 36), Ui.dp(this, 36));
        bp.topMargin = Ui.dp(this, 18);
        bp.bottomMargin = Ui.dp(this, 18);
        overlay.addView(bar, bp);

        statusLine = new TextView(this);
        statusLine.setText("starting…");
        statusLine.setTextColor(Ui.DIM);
        statusLine.setTextSize(12);
        statusLine.setTypeface(Typeface.MONOSPACE);
        statusLine.setGravity(Gravity.CENTER);
        overlay.addView(statusLine);

        elapsedLine = new TextView(this);
        elapsedLine.setTextColor(Ui.DIM);
        elapsedLine.setTextSize(12);
        elapsedLine.setGravity(Gravity.CENTER);
        elapsedLine.setPadding(0, Ui.dp(this, 8), 0, 0);
        overlay.addView(elapsedLine);

        hintLine = new TextView(this);
        hintLine.setTextColor(0xFF6A7280);
        hintLine.setTextSize(11);
        hintLine.setGravity(Gravity.CENTER);
        hintLine.setPadding(0, Ui.dp(this, 22), 0, 0);
        hintLine.setText("Reading the install and building the city.");
        overlay.addView(hintLine);

        return overlay;
    }

    private File logFile() {
        File ext = getExternalFilesDir(null);
        return new File(ext != null ? ext : getFilesDir(), "last-run.log");
    }

    private final Runnable poll = new Runnable() {
        @Override
        public void run() {
            if (!running) {
                String last = tailLine();
                if (last != null) {
                    if (last.contains("running")) {
                        goRunning();
                    } else {
                        statusLine.setText(last);
                    }
                }
                long secs = (System.currentTimeMillis() - startedAt) / 1000;
                elapsedLine.setText(secs < 60
                        ? (secs + "s")
                        : (secs / 60 + "m " + secs % 60 + "s"));
                if (secs > 120) {
                    hintLine.setText("Taking longer than expected. If the line "
                                   + "above stops changing, the memory figure "
                                   + "in it is the thing to look at.");
                }
            }
            handler.postDelayed(this, 250);
        }
    };

    private void goRunning() {
        running = true;
        if (overlay != null) overlay.setVisibility(View.GONE);
        goImmersive();
    }

    /** The last non-empty line of the native log, cheaply. */
    private String tailLine() {
        File f = logFile();
        if (!f.isFile()) return null;
        long len = f.length();
        if (len == lastLogSize) return null;      // nothing new since last time
        lastLogSize = len;
        RandomAccessFile raf = null;
        try {
            raf = new RandomAccessFile(f, "r");
            int want = (int) Math.min(len, 4096L);
            raf.seek(len - want);
            byte[] buf = new byte[want];
            raf.readFully(buf);
            String s = new String(buf, "UTF-8");
            String[] lines = s.split("\n");
            for (int i = lines.length - 1; i >= 0; i--) {
                String t = lines[i].trim();
                if (!t.isEmpty()) return t;
            }
        } catch (Exception e) {
            return null;
        } finally {
            try { if (raf != null) raf.close(); } catch (Exception ignored) {}
        }
        return null;
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus && running) goImmersive();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (running) goImmersive();
    }

    private void goImmersive() {
        View v = getWindow().getDecorView();
        if (Build.VERSION.SDK_INT >= 30) {
            // Android 11+: the old flags below are not enough any more - the status bar stayed
            // drawn over the game. The bars come back with a swipe from the edge and go again.
            getWindow().setDecorFitsSystemWindows(false);
            android.view.WindowInsetsController c = v.getWindowInsetsController();
            if (c != null) {
                c.hide(android.view.WindowInsets.Type.systemBars());
                c.setSystemBarsBehavior(android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        }
        // IMMERSIVE, not IMMERSIVE_STICKY. Sticky keeps re-hiding the bars
        // after every swipe, which is right for a game that is responding and
        // very wrong for one that is not - it was how the system UI ended up
        // unreachable.
        v.setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE
              | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
              | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
              | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
              | View.SYSTEM_UI_FLAG_FULLSCREEN
              | View.SYSTEM_UI_FLAG_IMMERSIVE);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            if (lp.layoutInDisplayCutoutMode != WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES) {
                lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
                getWindow().setAttributes(lp);
            }
        }
    }
}
