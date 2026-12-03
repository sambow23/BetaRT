import mcrtx.bridge.McrtxSettings;
import mcrtx.bridge.McrtxSettingsStore;

/** Main's categories, less Distant Terrain (the direct renderer has none). */
final class McrtxSettingsCategories {
    private static final McrtxSettingsCategoryUi GAMEPLAY = new McrtxOptionsSettingsUi("Gameplay", McrtxSettings.GAMEPLAY);
    private static final McrtxSettingsCategoryUi GRAPHICS = new McrtxOptionsSettingsUi("Graphics", McrtxSettings.GRAPHICS);
    private static final McrtxSettingsCategoryUi DEBUG = new McrtxOptionsSettingsUi("Debug", McrtxSettings.DEBUG);
    private static final McrtxSettingsCategoryUi MATERIAL = new McrtxMaterialSettingsUi();

    private McrtxSettingsCategories() {
    }

    static McrtxSettingsCategoryUi get(int category) {
        if (category == McrtxSettingsStore.CATEGORY_GRAPHICS) return GRAPHICS;
        if (category == McrtxSettingsStore.CATEGORY_DEBUG) return DEBUG;
        if (category == McrtxSettingsStore.CATEGORY_MATERIAL) return MATERIAL;
        return GAMEPLAY;
    }

    static void applySavedSettings() {
        GAMEPLAY.applySavedSettings();
        DEBUG.applySavedSettings();
        MATERIAL.applySavedSettings();
        GRAPHICS.applySavedSettings();
    }
}
