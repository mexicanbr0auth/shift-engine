// Shared Android settings.txt persistence, profile save path lookup, and
// cross-fade activity transition utilities shared by SetupActivity and DriveActivity.
package net.shiftengine.drive;

import android.app.Activity;
import android.content.Context;
import android.content.SharedPreferences;
import android.os.Build;
import android.os.Environment;
import android.os.StatFs;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

public final class LauncherSettingsStore {
    public static final String KEY_PRESET = "preset";
    public static final String KEY_TOUCH_CONTROLS = "touch-controls";
    public static final String KEY_TOUCH_STEER = "touch-steer";
    public static final String KEY_TOUCH_HUD_PRESET = "touch-hud-preset";
    public static final String KEY_TOUCH_HUD_PRIMARY = "touch-hud-primary";
    public static final String KEY_TOUCH_HUD_SECONDARY = "touch-hud-secondary";
    public static final String KEY_TOUCH_SCALE = "touch-scale";
    public static final String KEY_TOUCH_OPACITY = "touch-opacity";
    public static final String KEY_TOUCH_HUD_FPS = "touch-hud-fps";
    public static final String KEY_NO_TOUCH_HUD_FPS = "no-touch-hud-fps";
    public static final String KEY_TOUCH_HUD_GLOW = "touch-hud-glow";
    public static final String KEY_NO_TOUCH_HUD_GLOW = "no-touch-hud-glow";
    public static final String KEY_FPS_CAP = "fps-cap";
    public static final String KEY_VSYNC = "vsync";
    public static final String KEY_MALI_DIAGNOSTICS = "android-mali-diagnostics";
    public static final String KEY_MALI_CACHE = "android-mali-cache";
    public static final String KEY_GPU_DRIVER = "android-gpu-driver";
    public static final String KEY_BCN_MODE = "android-bcn-mode";
    public static final String KEY_GPU_WORLD = "android-gpu-world";
    public static final String KEY_VK_QUEUE = "android-vk-queue";
    public static final String KEY_COMPACT_HDR = "android-compact-hdr";
    public static final String KEY_VK_VALIDATION = "android-vk-validation";
    public static final String KEY_TEXTURE_CAP = "texture-cap";
    public static final String KEY_ANISOTROPY = "anisotropy";
    public static final String KEY_DRS_ON = "drs";
    public static final String KEY_DRS_OFF = "no-drs";

    public static final String[] PRESET_LABELS = {
            "Low Power", "Perf 120", "Smooth 60", "Quality 30", "Best", "Mali Balanced", "Mali Perf", "Mali Quality", "Mali Legacy"
    };
    public static final String[] PRESET_VALUES = {
            "low-power", "performance-120", "smooth-60", "quality-30", "ultra", "mali-balanced", "mali-performance", "mali-quality", "mali-legacy"
    };

    public static final String[] TOUCH_LABELS = { "Auto", "On", "Off" };
    public static final String[] TOUCH_VALUES = { "auto", "on", "off" };

    public static final String[] STEER_LABELS = { "Buttons", "Tilt", "Thumbstick" };
    public static final String[] STEER_VALUES = { "buttons", "tilt", "stick" };

    public static final String[] HUD_TOGGLE_LABELS = { "On", "Off" };
    public static final String[] HUD_TOGGLE_VALUES = { "on", "off" };
    public static final String[] TOUCH_HUD_LABELS = { "Ultra Minimal", "Neon", "Classic", "Performance", "Custom" };
    public static final String[] TOUCH_HUD_VALUES = { "minimal", "neon", "classic", "performance", "custom" };
    public static final String[] TOUCH_SCALE_LABELS = { "80%", "90%", "100%", "110%", "120%", "130%" };
    public static final String[] TOUCH_SCALE_VALUES = { "80", "90", "100", "110", "120", "130" };
    public static final String[] TOUCH_OPACITY_LABELS = { "40%", "55%", "70%", "85%", "100%" };
    public static final String[] TOUCH_OPACITY_VALUES = { "40", "55", "70", "85", "100" };
    public static final String[] TOUCH_PRIMARY_LABELS = { "Preset", "Violet", "Cyan", "Magenta", "Amber" };
    public static final String[] TOUCH_PRIMARY_VALUES = { "default", "#A840FF", "#00D9FF", "#F90064", "#FFB81C" };
    public static final String[] TOUCH_SECONDARY_LABELS = { "Preset", "Cyan", "Violet", "Blue", "White" };
    public static final String[] TOUCH_SECONDARY_VALUES = { "default", "#00D9FF", "#A840FF", "#2C8CE8", "#F5F7FF" };

    public static final String[] FPS_LABELS = { "30", "40", "60", "120", "Display" };
    public static final String[] FPS_VALUES = { "30", "40", "60", "120", "display" };

    public static final String[] VSYNC_LABELS = { "FIFO", "Mailbox", "Immediate" };
    public static final String[] VSYNC_VALUES = { "fifo", "mailbox", "immediate" };

    public static final String[] DRIVER_LABELS = { "Auto", "Turnip", "System", "System Vulkan — Mali Optimized" };
    public static final String[] DRIVER_VALUES = { "auto", "turnip", "system", "mali-system" };

    public static final String[] TEXTURE_CAP_LABELS = {"Full", "1024", "512", "256"};
    public static final String[] TEXTURE_CAP_VALUES = {"0", "1024", "512", "256"};
    public static final String[] ANISOTROPY_LABELS = {"1x", "2x", "4x", "8x", "16x"};
    public static final String[] ANISOTROPY_VALUES = {"1", "2", "4", "8", "16"};
    // Texture format policy: which GPU format BC source textures are
    // transcoded to. Unsupported choices fall back to Auto at runtime;
    // "software" is the legacy value for RGBA8.
    public static final String[] BCN_MODE_LABELS = {"Auto", "BC native", "RGBA8", "ETC2", "ASTC"};
    public static final String[] BCN_MODE_VALUES = {"auto", "bc", "rgba8", "etc2", "astc"};
    public static final String[] GPU_WORLD_LABELS = {"Auto", "Direct", "GPU-driven"};
    public static final String[] GPU_WORLD_VALUES = {"auto", "direct", "gpu"};
    public static final String[] VK_QUEUE_LABELS = {"Default", "Single queue"};
    public static final String[] VK_QUEUE_VALUES = {"default", "single"};
    public static final String[] COMPACT_HDR_LABELS = {"Auto", "Legacy HDR"};
    public static final String[] COMPACT_HDR_VALUES = {"auto", "legacy"};
    public static final String[] VALIDATION_LABELS = {"Off", "On"};
    public static final String[] VALIDATION_VALUES = {"0", "1"};
    public static final String[] DRS_LABELS = {"Auto", "On", "Off"};
    public static final String[] DRS_VALUES = {"auto", "on", "off"};

    public static final String[] GAME_IDS = { "fh1", "fh2", "fm3", "fm4" };
    public static final String[] GAME_BADGES = { "FH1", "FH2", "FM3", "FM4" };
    public static final String[] GAME_TITLES = {
            "Forza Horizon", "Forza Horizon 2", "Forza Motorsport 3", "Forza Motorsport 4"
    };
    public static final String[] GAME_SUBTITLES = {
            "SHIFT DRIVE  •  COLORADO",
            "SHIFT DRIVE  •  SOUTHERN EUROPE",
            "SHIFT DRIVE  •  CIRCUIT RACING",
            "SHIFT DRIVE  •  AUTOVISTA & CIRCUIT"
    };

    private static final String PREFS_NAME = "shift_launcher_prefs";
    private static final String PREF_PLAY_STORAGE_ROOT = "play_storage_root";
    private static final String PREF_ACTIVE_GAME_ID = "active_game_id";
    private static final long MIN_SD_PARTITION_BYTES = 1024L * 1024L * 1024L; // Ignore < 1 GiB boot partitions (e.g. FAT boot)

    public static final class StorageOption {
        public final File rootDir;
        public final String label;
        public final String shortName;
        public final boolean isSdCard;
        public final long totalBytes;
        public final long freeBytes;
        public final boolean hasPlayData;

        public StorageOption(File rootDir, String label, String shortName, boolean isSdCard,
                             long totalBytes, long freeBytes, boolean hasPlayData) {
            this.rootDir = rootDir;
            this.label = label;
            this.shortName = shortName;
            this.isSdCard = isSdCard;
            this.totalBytes = totalBytes;
            this.freeBytes = freeBytes;
            this.hasPlayData = hasPlayData;
        }
    }

    public static String formatCompactBytes(long bytes) {
        if (bytes <= 0L) return "0 B";
        double gb = bytes / (1024.0 * 1024.0 * 1024.0);
        if (gb >= 10.0) return String.format(Locale.US, "%.0f GB", gb);
        if (gb >= 1.0) return String.format(Locale.US, "%.1f GB", gb);
        double mb = bytes / (1024.0 * 1024.0);
        return String.format(Locale.US, "%.0f MB", mb);
    }

    public static File getInternalFilesRoot(Context ctx) {
        if (ctx == null) return null;
        File ext = ctx.getExternalFilesDir(null);
        return ext != null ? ext : ctx.getFilesDir();
    }

    // Enumerates usable app-owned storage roots across Internal storage and mounted
    // SD card partitions (skipping tiny <1 GiB boot partitions unless they already hold play data).
    public static List<StorageOption> listPlayStorageOptions(Context ctx) {
        List<StorageOption> out = new ArrayList<>();
        if (ctx == null) return out;
        File[] dirs = ctx.getExternalFilesDirs(null);
        File internal = getInternalFilesRoot(ctx);
        if (dirs == null || dirs.length == 0) {
            if (internal != null) dirs = new File[] { internal };
            else return out;
        }
        int sdCount = 0;
        List<File> validSd = new ArrayList<>();
        for (int i = 1; i < dirs.length; ++i) {
            File d = dirs[i];
            if (d == null) continue;
            try {
                if (!Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState(d))) continue;
                if (!d.exists()) d.mkdirs();
                if (!d.isDirectory()) continue;
                StatFs sf = new StatFs(d.getAbsolutePath());
                long total = sf.getTotalBytes();
                boolean hasPlay = hasAnyPlayData(d);
                if (total < MIN_SD_PARTITION_BYTES && !hasPlay) continue;
                validSd.add(d);
            } catch (Throwable ignored) {
            }
        }
        sdCount = validSd.size();

        if (dirs[0] != null) {
            File d0 = dirs[0];
            if (!d0.exists()) d0.mkdirs();
            long total = 0L, free = 0L;
            try {
                StatFs sf = new StatFs(d0.getAbsolutePath());
                total = sf.getTotalBytes();
                free = sf.getAvailableBytes();
            } catch (Throwable ignored) {
            }
            boolean hasPlay = hasAnyPlayData(d0);
            out.add(new StorageOption(
                    d0,
                    "Internal (" + formatCompactBytes(free) + ")",
                    "Internal",
                    false, total, free, hasPlay));
        }

        for (File sd : validSd) {
            long total = 0L, free = 0L;
            try {
                StatFs sf = new StatFs(sd.getAbsolutePath());
                total = sf.getTotalBytes();
                free = sf.getAvailableBytes();
            } catch (Throwable ignored) {
            }
            boolean hasPlay = hasAnyPlayData(sd);
            String volTag = extractVolumeTag(sd.getAbsolutePath());
            String shortName = (sdCount > 1 && !volTag.isEmpty()) ? ("SD " + volTag) : "SD Card";
            out.add(new StorageOption(
                    sd,
                    shortName + " (" + formatCompactBytes(free) + ")",
                    shortName,
                    true, total, free, hasPlay));
        }
        return out;
    }

    private static String extractVolumeTag(String absPath) {
        if (absPath == null) return "";
        String prefix = "/storage/";
        if (absPath.startsWith(prefix)) {
            int slash = absPath.indexOf('/', prefix.length());
            if (slash > prefix.length()) return absPath.substring(prefix.length(), slash);
        }
        return "";
    }

    public static File resolvePlayStorageRoot(Context ctx) {
        File fallback = getInternalFilesRoot(ctx);
        if (ctx == null) return fallback;
        try {
            SharedPreferences prefs = ctx.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
            String saved = prefs.getString(PREF_PLAY_STORAGE_ROOT, "");
            if (saved != null && !saved.isEmpty()) {
                for (StorageOption opt : listPlayStorageOptions(ctx)) {
                    if (opt.rootDir.getAbsolutePath().equals(saved)) {
                        return opt.rootDir;
                    }
                }
            }
        } catch (Throwable ignored) {
        }
        return fallback;
    }

    public static void setPlayStorageRoot(Context ctx, File rootDir) {
        if (ctx == null || rootDir == null) return;
        try {
            SharedPreferences prefs = ctx.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
            prefs.edit().putString(PREF_PLAY_STORAGE_ROOT, rootDir.getAbsolutePath()).apply();
        } catch (Throwable ignored) {
        }
    }

    public static String normalizeGameId(String raw) {
        if (raw == null) return "fh1";
        String id = raw.trim().toLowerCase(Locale.ROOT);
        if ("fh2".equals(id) || "fh2_ff".equals(id) || "horizon2".equals(id) || "4d530aa4".equals(id)) return "fh2";
        if ("fm3".equals(id) || "fm3_disc1".equals(id) || "fm3_disc2".equals(id) || "4d53084d".equals(id)) return "fm3";
        if ("fm4".equals(id) || "fm4_disc1".equals(id) || "fm4_disc2".equals(id) || "4d530910".equals(id)) return "fm4";
        return "fh1";
    }

    public static String getActiveGameId(Context ctx) {
        if (ctx == null) return "fh1";
        try {
            SharedPreferences prefs = ctx.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
            return normalizeGameId(prefs.getString(PREF_ACTIVE_GAME_ID, "fh1"));
        } catch (Throwable ignored) {
            return "fh1";
        }
    }

    public static void setActiveGameId(Context ctx, String gameId) {
        if (ctx == null) return;
        try {
            SharedPreferences prefs = ctx.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
            prefs.edit().putString(PREF_ACTIVE_GAME_ID, normalizeGameId(gameId)).apply();
        } catch (Throwable ignored) {
        }
    }

    public static String getGameDisplayName(String gameId) {
        String id = normalizeGameId(gameId);
        for (int i = 0; i < GAME_IDS.length; ++i) {
            if (GAME_IDS[i].equals(id)) return GAME_TITLES[i];
        }
        return GAME_TITLES[0];
    }

    public static String getGameSubtitle(String gameId) {
        String id = normalizeGameId(gameId);
        for (int i = 0; i < GAME_IDS.length; ++i) {
            if (GAME_IDS[i].equals(id)) return GAME_SUBTITLES[i];
        }
        return GAME_SUBTITLES[0];
    }

    // Isolated per-title storage root: <baseRoot>/games/<gameId>
    public static File resolveTitleStorageRoot(File baseRoot, String gameId) {
        if (baseRoot == null) return null;
        return new File(new File(baseRoot, "games"), normalizeGameId(gameId));
    }

    // Preserves pre-multi-game FH1 layouts (<root>/play, <root>/state, <root>/drive)
    // when games/fh1 has not been created yet. Non-FH1 titles are always strictly isolated.
    public static boolean usesLegacyFh1Layout(File filesRoot, File playStorageRoot, String gameId) {
        if (!"fh1".equals(normalizeGameId(gameId))) return false;
        if (filesRoot != null && resolveTitleStorageRoot(filesRoot, "fh1").exists()) return false;
        if (playStorageRoot != null && resolveTitleStorageRoot(playStorageRoot, "fh1").exists()) return false;
        if (playStorageRoot != null) {
            if (new File(playStorageRoot, "play/play.txt").isFile()
                    || new File(playStorageRoot, "play/game/media").isDirectory()) {
                return true;
            }
        }
        if (filesRoot != null) {
            if (new File(filesRoot, "drive/save.txt").isFile()
                    || new File(filesRoot, "state/title-update-v4").isDirectory()
                    || new File(filesRoot, "state/mods").isDirectory()) {
                return true;
            }
        }
        return false;
    }

    public static File resolveTitlePlayDir(File playStorageRoot, File filesRoot, String gameId) {
        if (playStorageRoot == null) return null;
        if (usesLegacyFh1Layout(filesRoot, playStorageRoot, gameId)) {
            return new File(playStorageRoot, "play");
        }
        return new File(resolveTitleStorageRoot(playStorageRoot, gameId), "play");
    }

    public static File resolveTitleStateDir(File filesRoot, File playStorageRoot, String gameId) {
        if (filesRoot == null) return null;
        if (usesLegacyFh1Layout(filesRoot, playStorageRoot, gameId)) {
            return new File(filesRoot, "state");
        }
        return new File(resolveTitleStorageRoot(filesRoot, gameId), "state");
    }

    public static File resolveTitleSavesRoot(File filesRoot, File playStorageRoot, String gameId) {
        if (filesRoot == null) return null;
        if (usesLegacyFh1Layout(filesRoot, playStorageRoot, gameId)) {
            return filesRoot;
        }
        return new File(resolveTitleStorageRoot(filesRoot, gameId), "saves");
    }

    public static File resolveTitleCacheDir(File filesRoot, String gameId) {
        File titleRoot = resolveTitleStorageRoot(filesRoot, gameId);
        return titleRoot != null ? new File(titleRoot, "cache") : null;
    }

    public static File resolveTitleBakesDir(File playStorageRoot, String gameId) {
        File titleRoot = resolveTitleStorageRoot(playStorageRoot, gameId);
        return titleRoot != null ? new File(titleRoot, "bakes") : null;
    }

    public static File resolveTitleConfigDir(File filesRoot, String gameId) {
        File titleRoot = resolveTitleStorageRoot(filesRoot, gameId);
        return titleRoot != null ? new File(titleRoot, "config") : null;
    }

    private static boolean hasAnyPlayData(File root) {
        if (root == null) return false;
        if (new File(root, "play/play.txt").isFile()) return true;
        for (String id : GAME_IDS) {
            if (new File(new File(new File(root, "games"), id), "play/play.txt").isFile()) return true;
        }
        return false;
    }

    private LauncherSettingsStore() {}

    public static File settingsFile(File filesRoot) {
        return new File(filesRoot, "settings.txt");
    }

    public static Map<String, String> readAll(File settingsFile) {
        Map<String, String> map = new LinkedHashMap<>();
        if (settingsFile == null || !settingsFile.isFile()) return map;
        try (BufferedReader br = new BufferedReader(
                new InputStreamReader(new FileInputStream(settingsFile), StandardCharsets.UTF_8))) {
            String line;
            while ((line = br.readLine()) != null) {
                String trimmed = line.trim();
                if (trimmed.isEmpty() || trimmed.startsWith("#")) continue;
                if (trimmed.startsWith("--")) trimmed = trimmed.substring(2);
                int sp = trimmed.indexOf(' ');
                if (sp < 0) {
                    map.put(trimmed, "");
                } else {
                    String k = trimmed.substring(0, sp).trim();
                    String v = trimmed.substring(sp + 1).trim();
                    if (!k.isEmpty()) map.put(k, v);
                }
            }
        } catch (Throwable ignored) {
        }
        return map;
    }

    public static void writeAll(File settingsFile, Map<String, String> values) {
        if (settingsFile == null || values == null) return;
        File parent = settingsFile.getParentFile();
        if (parent != null && !parent.exists()) parent.mkdirs();
        File tmp = new File(settingsFile.getParentFile(), settingsFile.getName() + ".tmp");
        try (OutputStreamWriter out = new OutputStreamWriter(
                new FileOutputStream(tmp), StandardCharsets.UTF_8)) {
            out.write("# shift-engine settings: managed by Shift Engine Android Launcher\n");
            for (Map.Entry<String, String> e : values.entrySet()) {
                String k = e.getKey();
                if (k == null || k.trim().isEmpty()) continue;
                String v = e.getValue();
                if (v == null || v.isEmpty()) {
                    out.write(k.trim() + "\n");
                } else {
                    out.write(k.trim() + " " + v.trim() + "\n");
                }
            }
            out.flush();
        } catch (Throwable ignored) {
            tmp.delete();
            return;
        }
        if (settingsFile.exists()) settingsFile.delete();
        tmp.renameTo(settingsFile);
    }

    public static String getOrDefault(Map<String, String> map, String key, String defVal) {
        if (map == null) return defVal;
        String v = map.get(key);
        return (v != null && !v.isEmpty()) ? v.toLowerCase(Locale.ROOT) : defVal;
    }

    public static int indexOfValue(String[] values, String target, int fallback) {
        if (target != null) {
            String t = target.toLowerCase(Locale.ROOT).trim();
            if ("wheel".equals(t) || "thumbstick".equals(t)) t = "stick";
            if ("always".equals(t)) t = "on";
            if ("0".equals(t) && values == FPS_VALUES) t = "display";
            if (values == PRESET_VALUES) {
                if ("low".equals(t) || "ultra-low".equals(t) || "ultra-low-30".equals(t)) t = "low-power";
                else if ("high".equals(t) || "best-graphics".equals(t)) t = "ultra";
                else if ("odin-120".equals(t)) t = "performance-120";
            }
            for (int i = 0; i < values.length; ++i) {
                if (values[i].equalsIgnoreCase(t)) return i;
            }
        }
        return fallback;
    }

    // Resolves the active profile's save.txt under filesRoot (profiles.txt ->
    // profiles/<name>/save.txt, or default drive/save.txt).
    public static File resolveActiveSaveFile(File filesRoot) {
        File defaultSave = new File(new File(filesRoot, "drive"), "save.txt");
        File profilesTxt = new File(filesRoot, "profiles.txt");
        if (!profilesTxt.isFile()) return defaultSave;
        String active = "default";
        try (BufferedReader br = new BufferedReader(
                new InputStreamReader(new FileInputStream(profilesTxt), StandardCharsets.UTF_8))) {
            String line;
            while ((line = br.readLine()) != null) {
                String t = line.trim();
                if (t.startsWith("active ")) {
                    String a = t.substring(7).trim();
                    if (!a.isEmpty()) active = a;
                    break;
                }
            }
        } catch (Throwable ignored) {
        }
        if ("default".equals(active)) return defaultSave;
        return new File(new File(new File(filesRoot, "profiles"), active), "save.txt");
    }

    // Smooth cross-fade activity transition (API 34+ overrideActivityTransition
    // with automatic fallback to overridePendingTransition on API 29-33).
    @SuppressWarnings("deprecation")
    public static void applyCrossFadeTransition(Activity activity, boolean closing) {
        if (activity == null) return;
        try {
            if (Build.VERSION.SDK_INT >= 34) {
                int type = closing
                        ? Activity.OVERRIDE_TRANSITION_CLOSE
                        : Activity.OVERRIDE_TRANSITION_OPEN;
                activity.overrideActivityTransition(
                        type, android.R.anim.fade_in, android.R.anim.fade_out);
            } else {
                activity.overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out);
            }
        } catch (Throwable ignored) {
            try {
                activity.overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out);
            } catch (Throwable ignored2) {
            }
        }
    }

    // Lightweight Java fallback parser for drive/save.txt if JNI inspection is unavailable.
    public static final class FallbackSaveInfo {
        public boolean hasSave = false;
        public String car = "";
        public long credits = 0L;
        public int garageCars = 0;
        public int signsFound = 0;
        public int level = 0;
    }

    public static FallbackSaveInfo parseSaveFileFallback(File saveTxt) {
        FallbackSaveInfo info = new FallbackSaveInfo();
        if (saveTxt == null || !saveTxt.isFile()) return info;
        try (BufferedReader br = new BufferedReader(
                new InputStreamReader(new FileInputStream(saveTxt), StandardCharsets.UTF_8))) {
            String line;
            List<String> lines = new ArrayList<>();
            while ((line = br.readLine()) != null) lines.add(line.trim());
            if (lines.isEmpty() || !lines.get(0).startsWith("shift-drive-save")) return info;
            info.hasSave = true;
            for (String l : lines) {
                if (l.startsWith("car ")) {
                    info.car = l.substring(4).trim();
                } else if (l.startsWith("credits ")) {
                    String[] parts = l.substring(8).trim().split("\\s+");
                    if (parts.length >= 1) info.credits = Long.parseLong(parts[0]);
                } else if (l.startsWith("garage ")) {
                    String rest = l.substring(7).trim();
                    if (!rest.isEmpty()) info.garageCars = rest.split("\\s+").length;
                } else if (l.startsWith("signs ")) {
                    String rest = l.substring(6).trim();
                    if (!rest.isEmpty()) info.signsFound = rest.split("\\s+").length;
                } else if (l.startsWith("level ")) {
                    info.level = Integer.parseInt(l.substring(6).trim());
                }
            }
        } catch (Throwable ignored) {
        }
        return info;
    }
}
