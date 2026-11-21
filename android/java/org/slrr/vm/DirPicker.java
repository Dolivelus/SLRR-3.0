package org.slrr.vm;

import android.app.AlertDialog;
import android.content.Context;
import android.content.DialogInterface;
import android.graphics.Color;
import android.os.Environment;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;

import java.io.File;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;

/**
 * A plain folder browser over java.io.File.
 *
 * Not the Storage Access Framework, deliberately. SAF hands back a
 * content:// tree URI, and the thing that has to open these files is 30,000
 * lines of C++ calling fopen() tens of thousands of times during a load.
 * Bridging that to SAF would mean either copying the whole 686 MB install
 * into app storage or routing every read through JNI and a file descriptor
 * cache. A real path and All-files access is the honest arrangement for a
 * sideloaded game loader.
 */
class DirPicker {

    interface OnPicked { void picked(File dir); }

    private final Context ctx;
    private final OnPicked cb;
    private File at;
    private ArrayAdapter<String> adapter;
    private TextView pathView;
    private TextView hintView;
    private final List<File> entries = new ArrayList<>();

    DirPicker(Context ctx, File start, OnPicked cb) {
        this.ctx = ctx;
        this.cb = cb;
        this.at = (start != null && start.isDirectory())
                ? start : Environment.getExternalStorageDirectory();
        if (this.at == null || !this.at.isDirectory()) this.at = new File("/");
    }

    void show() {
        final int pad = Ui.dp(ctx, 12);

        LinearLayout root = new LinearLayout(ctx);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(pad, pad, pad, pad);

        pathView = new TextView(ctx);
        pathView.setTextSize(12);
        pathView.setTextColor(Ui.DIM);
        pathView.setPadding(0, 0, 0, pad / 2);
        root.addView(pathView);

        hintView = new TextView(ctx);
        hintView.setTextSize(12);
        hintView.setPadding(0, 0, 0, pad / 2);
        root.addView(hintView);

        ListView list = new ListView(ctx);
        adapter = new ArrayAdapter<String>(ctx,
                android.R.layout.simple_list_item_1, new ArrayList<String>()) {
            @Override
            public View getView(int position, View convert, ViewGroup parent) {
                TextView tv = (TextView) super.getView(position, convert, parent);
                tv.setTextColor(Color.WHITE);
                tv.setTextSize(15);
                return tv;
            }
        };
        list.setAdapter(adapter);
        root.addView(list, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, Ui.dp(ctx, 320)));

        final AlertDialog dlg = new AlertDialog.Builder(ctx)
                .setTitle("Pick the SLRR folder")
                .setView(root)
                .setNegativeButton("Cancel", null)
                .setPositiveButton("Use this folder", new DialogInterface.OnClickListener() {
                    @Override public void onClick(DialogInterface d, int w) {
                        cb.picked(at);
                    }
                })
                .create();

        list.setOnItemClickListener(new AdapterView.OnItemClickListener() {
            @Override
            public void onItemClick(AdapterView<?> p, View v, int pos, long id) {
                File next = entries.get(pos);
                if (next != null && next.isDirectory()) {
                    at = next;
                    refill();
                }
            }
        });

        refill();
        dlg.show();
    }

    private void refill() {
        pathView.setText(at.getAbsolutePath());

        int packs = GameDir.packCount(at);
        if (GameDir.looksRight(at)) {
            hintView.setTextColor(Ui.GOOD);
            hintView.setText("This looks like an SLRR install - " + packs + " packs");
        } else {
            hintView.setTextColor(Ui.DIM);
            hintView.setText(packs > 0
                    ? packs + " pack(s) here, but no system.rpk"
                    : "Keep going - looking for a folder with system.rpk in it");
        }

        entries.clear();
        adapter.clear();

        File up = at.getParentFile();
        if (up != null) {
            entries.add(up);
            adapter.add(".. (" + up.getAbsolutePath() + ")");
        }

        File[] kids = at.listFiles();
        if (kids == null) {
            adapter.add("(cannot read this folder - grant All files access)");
            entries.add(null);
            adapter.notifyDataSetChanged();
            return;
        }
        List<File> dirs = new ArrayList<>();
        for (File f : kids) if (f.isDirectory() && !f.getName().startsWith(".")) dirs.add(f);
        File[] sorted = dirs.toArray(new File[0]);
        Arrays.sort(sorted, new Comparator<File>() {
            @Override public int compare(File a, File b) {
                return a.getName().compareToIgnoreCase(b.getName());
            }
        });
        for (File f : sorted) {
            entries.add(f);
            adapter.add(GameDir.looksRight(f) ? (f.getName() + "   ✓") : f.getName());
        }
        adapter.notifyDataSetChanged();
    }
}
