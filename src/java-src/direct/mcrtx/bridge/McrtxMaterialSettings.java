package mcrtx.bridge;

import java.util.Map;

/**
 * Water's body: main's settings and keys. The colour is what the measurement distance of water
 * leaves of white light; OpenRemix lights what the water absorbs as a surface of that colour, so
 * it is also deep water's own colour in the sun (a pale one is white water).
 */
public final class McrtxMaterialSettings {
    public static final String WATER_TRANSMITTANCE_RED_KEY = "MCRTX_WATER_TRANSMITTANCE_COLOR_R";
    public static final String WATER_TRANSMITTANCE_GREEN_KEY = "MCRTX_WATER_TRANSMITTANCE_COLOR_G";
    public static final String WATER_TRANSMITTANCE_BLUE_KEY = "MCRTX_WATER_TRANSMITTANCE_COLOR_B";
    public static final String WATER_TRANSMITTANCE_DISTANCE_KEY = "MCRTX_WATER_TRANSMITTANCE_MEASUREMENT_DISTANCE";
    public static final String WATER_REFRACTIVE_INDEX_KEY = "MCRTX_WATER_REFRACTIVE_INDEX";

    public static final int MIN_WATER_TRANSMITTANCE_COLOR_HUNDREDTHS = 1;
    public static final int MAX_WATER_TRANSMITTANCE_COLOR_HUNDREDTHS = 100;
    public static final int DEFAULT_WATER_TRANSMITTANCE_RED_HUNDREDTHS = 2;
    public static final int DEFAULT_WATER_TRANSMITTANCE_GREEN_HUNDREDTHS = 8;
    public static final int DEFAULT_WATER_TRANSMITTANCE_BLUE_HUNDREDTHS = 22;
    public static final int MIN_WATER_TRANSMITTANCE_DISTANCE_HUNDREDTHS = 1;
    public static final int MAX_WATER_TRANSMITTANCE_DISTANCE_HUNDREDTHS = 2500;
    public static final int DEFAULT_WATER_TRANSMITTANCE_DISTANCE_HUNDREDTHS = 1000;
    public static final int MIN_WATER_REFRACTIVE_INDEX_THOUSANDTHS = 1000;
    public static final int MAX_WATER_REFRACTIVE_INDEX_THOUSANDTHS = 3000;
    public static final int DEFAULT_WATER_REFRACTIVE_INDEX_THOUSANDTHS = 1333;

    public static final int RED = 0, GREEN = 1, BLUE = 2, DISTANCE = 3, REFRACTIVE_INDEX = 4, COUNT = 5;
    private static final String[] KEYS = {WATER_TRANSMITTANCE_RED_KEY, WATER_TRANSMITTANCE_GREEN_KEY,
        WATER_TRANSMITTANCE_BLUE_KEY, WATER_TRANSMITTANCE_DISTANCE_KEY, WATER_REFRACTIVE_INDEX_KEY};
    private static final int[] MINIMUM = {MIN_WATER_TRANSMITTANCE_COLOR_HUNDREDTHS, MIN_WATER_TRANSMITTANCE_COLOR_HUNDREDTHS,
        MIN_WATER_TRANSMITTANCE_COLOR_HUNDREDTHS, MIN_WATER_TRANSMITTANCE_DISTANCE_HUNDREDTHS, MIN_WATER_REFRACTIVE_INDEX_THOUSANDTHS};
    private static final int[] MAXIMUM = {MAX_WATER_TRANSMITTANCE_COLOR_HUNDREDTHS, MAX_WATER_TRANSMITTANCE_COLOR_HUNDREDTHS,
        MAX_WATER_TRANSMITTANCE_COLOR_HUNDREDTHS, MAX_WATER_TRANSMITTANCE_DISTANCE_HUNDREDTHS, MAX_WATER_REFRACTIVE_INDEX_THOUSANDTHS};
    private static final int[] DEFAULT = {DEFAULT_WATER_TRANSMITTANCE_RED_HUNDREDTHS, DEFAULT_WATER_TRANSMITTANCE_GREEN_HUNDREDTHS,
        DEFAULT_WATER_TRANSMITTANCE_BLUE_HUNDREDTHS, DEFAULT_WATER_TRANSMITTANCE_DISTANCE_HUNDREDTHS, DEFAULT_WATER_REFRACTIVE_INDEX_THOUSANDTHS};
    private static final int[] values = DEFAULT.clone();

    private McrtxMaterialSettings() {
    }

    /** Hundredths, or thousandths for the refractive index. */
    public static int get(int setting) { synchronized (McrtxSettingsStore.LOCK) { McrtxSettingsStore.ensureLoadedLocked(); return values[setting]; } }
    public static int minimum(int setting) { return MINIMUM[setting]; }
    public static int maximum(int setting) { return MAXIMUM[setting]; }
    public static int defaultValue(int setting) { return DEFAULT[setting]; }
    public static int scale(int setting) { return setting == REFRACTIVE_INDEX ? 1000 : 100; }
    public static float value(int setting) { return (float) get(setting) / scale(setting); }

    public static void set(int setting, int value) {
        synchronized (McrtxSettingsStore.LOCK) {
            McrtxSettingsStore.ensureLoadedLocked();
            int normalized = McrtxRuntimeSettingParser.clamp(value, MINIMUM[setting], MAXIMUM[setting]);
            if (values[setting] == normalized) return;
            values[setting] = normalized;
            McrtxSettingsStore.saveLocked();
        }
    }

    public static int getWaterTransmittanceRedHundredths() { return get(RED); }
    public static int getWaterTransmittanceGreenHundredths() { return get(GREEN); }
    public static int getWaterTransmittanceBlueHundredths() { return get(BLUE); }
    public static int getWaterTransmittanceDistanceHundredths() { return get(DISTANCE); }
    public static int getWaterRefractiveIndexThousandths() { return get(REFRACTIVE_INDEX); }
    public static void setWaterTransmittanceRedHundredths(int value) { set(RED, value); }
    public static void setWaterTransmittanceGreenHundredths(int value) { set(GREEN, value); }
    public static void setWaterTransmittanceBlueHundredths(int value) { set(BLUE, value); }
    public static void setWaterTransmittanceDistanceHundredths(int value) { set(DISTANCE, value); }
    public static void setWaterRefractiveIndexThousandths(int value) { set(REFRACTIVE_INDEX, value); }

    static void loadLocked(Map<String, String> fileValues) {
        for (int i = 0; i < COUNT; ++i)
            values[i] = McrtxRuntimeSettingParser.readScaledIntSetting(fileValues, KEYS[i], DEFAULT[i], MINIMUM[i], MAXIMUM[i], scale(i));
    }

    static void writeLocked(Map<String, String> fileValues) {
        for (int i = 0; i < COUNT; ++i)
            fileValues.put(KEYS[i], i == REFRACTIVE_INDEX ? McrtxRuntimeSettingFormatter.formatThousandthsValue(values[i])
                                                          : McrtxRuntimeSettingFormatter.formatHundredthsValue(values[i]));
    }
}
