import mcrtx.bridge.DirectBridge;
import mcrtx.bridge.McrtxMaterialSettings;
import mcrtx.render.DirectRenderer;
import net.minecraft.client.Minecraft;

/** Main's Material category, as far as the direct renderer has it: water's body. */
final class McrtxMaterialSettingsUi implements McrtxSettingsCategoryUi {
    // Main's control ids.
    private static final int[] SLIDER_IDS = {33, 34, 35, 36, 37};
    private static final int RESET_DEFAULTS_BUTTON_ID = 308;
    private static final String[] LABELS = {"Water Red: ", "Water Green: ", "Water Blue: ", "Water Distance: ", "Water IOR: "};
    /** Renderer control 8: the water body as "r,g,b,distance,index". */
    private static final int CONTROL_WATER = 8;

    public String getName() { return "Material"; }

    public void addControls(McrtxQuickSettingsScreen screen) {
        for (int setting = 0; setting < McrtxMaterialSettings.COUNT; ++setting)
            screen.addControl(new Slider(SLIDER_IDS[setting], screen.getControlX(), screen.takeNextRowY(), screen.getControlWidth(),
                McrtxQuickSettingsScreen.CONTROL_HEIGHT, setting));
        screen.addControl(new ke(RESET_DEFAULTS_BUTTON_ID, screen.getControlX(), screen.takeNextRowY(), screen.getControlWidth(),
            McrtxQuickSettingsScreen.CONTROL_HEIGHT, "Reset Material Defaults"));
    }

    public int handleButton(int id, int direction) {
        if (id != RESET_DEFAULTS_BUTTON_ID) return UPDATE_NONE;
        for (int setting = 0; setting < McrtxMaterialSettings.COUNT; ++setting)
            McrtxMaterialSettings.set(setting, McrtxMaterialSettings.defaultValue(setting));
        applyWater();
        return UPDATE_REBUILD;
    }

    public void refreshButtons(McrtxQuickSettingsScreen screen) { }

    public void applySavedSettings() { applyWater(); }

    private static void applyWater() {
        StringBuilder text = new StringBuilder();
        for (int setting = 0; setting < McrtxMaterialSettings.COUNT; ++setting)
            text.append(setting == 0 ? "" : ",").append(McrtxMaterialSettings.value(setting));
        DirectBridge.control(CONTROL_WATER, 0, 0, 0, text.toString());
    }

    private static String format(int setting, int value) {
        int scale = McrtxMaterialSettings.scale(setting);
        String fraction = Integer.toString(scale + value % scale).substring(1);
        return LABELS[setting] + value / scale + "." + fraction;
    }

    private static final class Slider extends ke {
        private final int setting, minimum, maximum;
        private boolean dragging;
        private float position;

        Slider(int id, int x, int y, int width, int height, int setting) {
            super(id, x, y, width, height, "");
            this.setting = setting;
            minimum = McrtxMaterialSettings.minimum(setting);
            maximum = McrtxMaterialSettings.maximum(setting);
            sync();
        }

        protected int a(boolean hovered) { return 0; }
        protected void b(Minecraft minecraft, int mouseX, int mouseY) {
            if (!this.h) return;
            if (dragging) update(mouseX); else sync();
            DirectRenderer.color(1, 1, 1, 1);
            int thumbX = this.c + (int) (position * (float) (this.a - 8));
            this.b(thumbX, this.d, 0, 66, 4, 20);
            this.b(thumbX + 4, this.d, 196, 66, 4, 20);
        }
        public boolean c(Minecraft minecraft, int mouseX, int mouseY) {
            if (!super.c(minecraft, mouseX, mouseY)) return false;
            dragging = true; update(mouseX); return true;
        }
        public void a(int mouseX, int mouseY) { dragging = false; sync(); }

        private void sync() {
            int value = McrtxMaterialSettings.get(setting);
            position = (float) (value - minimum) / (float) (maximum - minimum);
            this.e = format(setting, value);
        }
        private void update(int mouseX) {
            float next = Math.max(0, Math.min(1, (float) (mouseX - (this.c + 4)) / (float) (this.a - 8)));
            int value = minimum + Math.round(next * (float) (maximum - minimum));
            position = (float) (value - minimum) / (float) (maximum - minimum);
            if (value != McrtxMaterialSettings.get(setting)) { McrtxMaterialSettings.set(setting, value); applyWater(); }
            this.e = format(setting, value);
        }
    }
}
