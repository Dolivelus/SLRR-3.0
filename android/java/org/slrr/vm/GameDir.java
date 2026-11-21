package org.slrr.vm;

import java.io.File;

/**
 * What makes a folder an SLRR install.
 *
 * The host is handed this directory and reads the pack files and the class
 * corpus out of it. `system.rpk` is the single strongest marker: a stock
 * install has sixteen packs at the top level and that one is always among
 * them. Checking for it here means a wrong folder is caught in the launcher,
 * with a message, rather than thirty seconds later in a native log.
 */
final class GameDir {
    private GameDir() {}

    static boolean looksRight(File dir) {
        if (dir == null || !dir.isDirectory()) return false;
        return new File(dir, "system.rpk").isFile()
            || new File(dir, "System.rpk").isFile();
    }

    static int packCount(File dir) {
        if (dir == null || !dir.isDirectory()) return 0;
        String[] names = dir.list();
        if (names == null) return 0;
        int n = 0;
        for (String s : names) if (s.toLowerCase().endsWith(".rpk")) n++;
        return n;
    }

    static String describe(File dir) {
        if (dir == null) return "No folder chosen yet";
        if (!dir.exists()) return "That folder is gone";
        if (!dir.isDirectory()) return "That is a file, not a folder";
        if (!dir.canRead()) return "Cannot read it - grant All files access";
        int packs = packCount(dir);
        if (!looksRight(dir))
            return "No system.rpk here" + (packs > 0 ? " (" + packs + " other packs)" : "");
        return "Ready - " + packs + " packs";
    }
}
