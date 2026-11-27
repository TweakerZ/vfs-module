package com.tj.skyrim.launcher;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.InputStreamReader;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * The mod roots the runtime layers under Data, read from
 * {@code <game>/port/mods.txt}. Each non-empty line is a root (optionally
 * prefixed with {@code root=}), highest priority first, exactly as
 * runtime/modvfs.c reads it. The launcher uses the same list to find plugins
 * that are no longer copied into Data.
 */
final class ModManifest {

    private static final String FILE = "mods.txt";

    private ModManifest() {}

    /** The manifest in the chosen Skyrim folder, or null when no folder is set. */
    static File file(String folder) {
        if (folder == null) return null;
        return new File(new File(folder, "port"), FILE);
    }

    /** The roots in priority order; a relative path resolves against the game folder. */
    static List<File> roots(String folder) {
        List<File> roots = new ArrayList<>();
        File manifest = file(folder);
        if (manifest == null || !manifest.isFile()) return roots;
        File base = new File(folder);
        try (BufferedReader r = new BufferedReader(
                new InputStreamReader(new FileInputStream(manifest), "UTF-8"))) {
            String line;
            while ((line = r.readLine()) != null) {
                line = line.trim();
                if (line.isEmpty() || line.startsWith("#")) continue;
                if (line.startsWith("root=")) line = line.substring(5).trim();
                if (line.isEmpty()) continue;
                File root = new File(line);
                if (!root.isAbsolute()) root = new File(base, line);
                roots.add(root);
            }
        } catch (Exception ignored) {
        }
        return roots;
    }

    /**
     * The .esp/.esm names at the top of the roots. A root holds Data's
     * contents, so a plugin sits directly in the root; when two roots provide
     * the same name, the higher-priority spelling wins, like the runtime's
     * merged directory listing.
     */
    static List<String> pluginNames(String folder) {
        List<String> names = new ArrayList<>();
        for (File root : roots(folder)) {
            String[] list = root.list();
            if (list == null) continue;
            for (String f : list) {
                String low = f.toLowerCase(Locale.ROOT);
                if (!low.endsWith(".esp") && !low.endsWith(".esm")) continue;
                if (!containsIgnoreCase(names, f)) names.add(f);
            }
        }
        return names;
    }

    private static boolean containsIgnoreCase(List<String> list, String name) {
        for (String s : list) if (s.equalsIgnoreCase(name)) return true;
        return false;
    }
}