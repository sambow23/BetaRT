package mcrtx.bridge;

import java.io.BufferedWriter;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStreamWriter;
import java.nio.charset.StandardCharsets;
import java.util.Map;
import java.util.TreeMap;

/**
 * The settings of the in-game menu (Alt+B), kept in mcrtx-runtime.env as main's are, under main's
 * keys.
 */
public final class McrtxSettingsStore {
    public static final int CATEGORY_GAMEPLAY = 0;
    public static final int CATEGORY_GRAPHICS = 1;
    public static final int CATEGORY_DEBUG = 2;
    public static final int CATEGORY_MATERIAL = 3;
    /** Shown only while VR is active (VrController). */
    public static final int CATEGORY_VR = CATEGORY_MATERIAL + 1;
    public static final int CATEGORY_COUNT = CATEGORY_VR + 1;
    public static final int DEFAULT_CATEGORY = CATEGORY_GAMEPLAY;

    private static final String QUICK_SETTINGS_CATEGORY_KEY = "MCRTX_QUICK_SETTINGS_CATEGORY";

    static final Object LOCK = new Object();

    private static boolean loaded;
    private static Map<String, String> settingsSnapshot;
    private static int quickSettingsCategory = DEFAULT_CATEGORY;

    private McrtxSettingsStore() {
    }

    public static int getQuickSettingsCategory() {
        synchronized (LOCK) {
            ensureLoadedLocked();
            return quickSettingsCategory;
        }
    }

    public static void setQuickSettingsCategory(int category) {
        synchronized (LOCK) {
            ensureLoadedLocked();
            int normalized = category < 0 || category >= CATEGORY_COUNT ? DEFAULT_CATEGORY : category;
            if (quickSettingsCategory == normalized) return;
            quickSettingsCategory = normalized;
            saveLocked();
        }
    }

    static void ensureLoadedLocked() {
        if (loaded) {
            return;
        }
        Map<String, String> fileValues = new TreeMap<String, String>(McrtxRuntimeConfig.loadFileValuesSnapshot());
        settingsSnapshot = fileValues;
        McrtxSettings.loadLocked(fileValues);
        McrtxMaterialSettings.loadLocked(fileValues);
        quickSettingsCategory = McrtxRuntimeSettingParser.readIntSetting(fileValues, QUICK_SETTINGS_CATEGORY_KEY, DEFAULT_CATEGORY, 0, CATEGORY_COUNT - 1);
        loaded = true;
    }

    /** Writes the file: every key it held, and the menu's settings. */
    static void saveLocked() {
        Map<String, String> fileValues = new TreeMap<String, String>(settingsSnapshot);
        McrtxSettings.writeLocked(fileValues);
        McrtxMaterialSettings.writeLocked(fileValues);
        fileValues.put(QUICK_SETTINGS_CATEGORY_KEY, Integer.toString(quickSettingsCategory));
        writeFileValues(fileValues);
        settingsSnapshot = fileValues;
    }

    private static void writeFileValues(Map<String, String> values) {
        File configFile = McrtxRuntimeConfig.resolveConfigFile();
        File parentDirectory = configFile.getParentFile();
        if (parentDirectory != null && !parentDirectory.isDirectory()) {
            parentDirectory.mkdirs();
        }
        BufferedWriter writer = null;
        try {
            writer = new BufferedWriter(new OutputStreamWriter(new FileOutputStream(configFile), StandardCharsets.US_ASCII));
            for (Map.Entry<String, String> entry : values.entrySet()) {
                String key = entry.getKey() == null ? "" : entry.getKey().trim();
                if (key.isEmpty()) {
                    continue;
                }
                String value = entry.getValue();
                writer.write(key);
                writer.write('=');
                writer.write(value == null ? "" : value.trim());
                writer.newLine();
            }
        } catch (IOException exception) {
            System.out.println("[mcrtx] Failed to save runtime settings: " + exception);
        } finally {
            if (writer != null) {
                try {
                    writer.close();
                } catch (IOException exception) {
                }
            }
        }
    }
}
