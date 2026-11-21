package org.slrr.vm;

import android.content.Context;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

/** Shared look. The whole UI is built in code, so there is no res/ to style. */
final class Ui {
    static final int BG     = 0xFF14161A;
    static final int CARD   = 0xFF1E2127;
    static final int TEXT   = 0xFFECEFF4;
    static final int DIM    = 0xFF9AA3B2;
    static final int GOOD   = 0xFF6FCF84;
    static final int BAD    = 0xFFE4766A;
    static final int ACCENT = 0xFFE0A33E;

    private Ui() {}

    static int dp(Context c, float v) {
        return Math.round(v * c.getResources().getDisplayMetrics().density);
    }

    static LinearLayout card(Context c) {
        LinearLayout l = new LinearLayout(c);
        l.setOrientation(LinearLayout.VERTICAL);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(CARD);
        bg.setCornerRadius(dp(c, 10));
        l.setBackground(bg);
        int p = dp(c, 14);
        l.setPadding(p, p, p, p);
        return l;
    }

    static TextView label(Context c, String s) {
        TextView t = new TextView(c);
        t.setText(s);
        t.setTextColor(DIM);
        t.setTextSize(11);
        t.setAllCaps(true);
        t.setLetterSpacing(0.08f);
        return t;
    }

    static TextView body(Context c, String s) {
        TextView t = new TextView(c);
        t.setText(s);
        t.setTextColor(TEXT);
        t.setTextSize(15);
        return t;
    }

    static Button button(Context c, String s, boolean primary) {
        Button b = new Button(c);
        b.setText(s);
        b.setAllCaps(false);
        b.setTextSize(15);
        b.setTextColor(primary ? 0xFF14161A : TEXT);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(primary ? ACCENT : 0xFF2B3039);
        bg.setCornerRadius(dp(c, 8));
        b.setBackground(bg);
        b.setPadding(dp(c, 16), dp(c, 10), dp(c, 16), dp(c, 10));
        b.setStateListAnimator(null);
        return b;
    }

    static LinearLayout.LayoutParams rowSpace(Context c, int top) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        p.topMargin = dp(c, top);
        return p;
    }

    static LinearLayout.LayoutParams weighted() {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        return p;
    }
}
