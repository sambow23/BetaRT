import mcrtx.bridge.DirectBridge;
import mcrtx.bridge.McrtxSettings;
import mcrtx.render.DirectRenderer;
import net.minecraft.client.Minecraft;

/** A category of McrtxSettings: a slider for each range, a button for each toggle, a selector for each choice. */
final class McrtxOptionsSettingsUi implements McrtxSettingsCategoryUi {
    /** Renderer control 9: an OpenRemix setting as "key=value". */
    private static final int CONTROL_CONFIG = 9;
    private static final int FIRST_ID = 100;
    private final String name;
    private final Object[] items;

    McrtxOptionsSettingsUi(String name, Object[] items) { this.name = name; this.items = items; }

    public String getName() { return name; }

    public void addControls(McrtxQuickSettingsScreen screen) {
        for (int i = 0; i < items.length; ++i) {
            if (items[i] instanceof McrtxSettings.Range) {
                if (((McrtxSettings.Range) items[i]).shown()) screen.addControl(new Slider(FIRST_ID + i, screen.getControlX(), screen.takeNextRowY(), screen.getControlWidth(),
                    McrtxQuickSettingsScreen.CONTROL_HEIGHT, (McrtxSettings.Range) items[i]));
            } else {
                McrtxSettings.Choice choice = (McrtxSettings.Choice) items[i];
                if (!choice.shown()) continue;
                if (choice.toggle()) screen.addControl(new ke(FIRST_ID + i, screen.getControlX(), screen.takeNextRowY(),
                    screen.getControlWidth(), McrtxQuickSettingsScreen.CONTROL_HEIGHT, choice.text()));
                else screen.addOptionSelector(FIRST_ID + i, choice.text());
            }
        }
    }

    public int handleButton(int id, int direction) {
        int at = id - FIRST_ID;
        if (at < 0 || at >= items.length || !(items[at] instanceof McrtxSettings.Choice)) return UPDATE_NONE;
        McrtxSettings.Choice choice = (McrtxSettings.Choice) items[at];
        choice.cycle(direction);
        apply(choice);
        // A switch with settings under it shows or hides them.
        for (Object item : items)
            if (choice.parentOf(item)) return UPDATE_REBUILD;
        return UPDATE_REFRESH;
    }

    public void refreshButtons(McrtxQuickSettingsScreen screen) {
        for (int i = 0; i < items.length; ++i) {
            if (!(items[i] instanceof McrtxSettings.Choice)) continue;
            ke button = screen.findButton(FIRST_ID + i);
            if (button != null) button.e = ((McrtxSettings.Choice) items[i]).text();
        }
    }

    public void applySavedSettings() {
        for (Object item : items) if (item instanceof McrtxSettings.Choice) apply((McrtxSettings.Choice) item);
    }

    private static void apply(McrtxSettings.Choice choice) {
        String value = choice.configValue();
        if (value == null) return;
        for (String key : choice.config) DirectBridge.control(CONTROL_CONFIG, 0, 0, 0, key + "=" + value);
    }

    private static final class Slider extends ke {
        private final McrtxSettings.Range range;
        private boolean dragging;
        private float position;

        Slider(int id, int x, int y, int width, int height, McrtxSettings.Range range) {
            super(id, x, y, width, height, "");
            this.range = range;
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
            position = (float) (range.get() - range.minimum) / (float) (range.maximum - range.minimum);
            this.e = range.text();
        }
        private void update(int mouseX) {
            float next = Math.max(0, Math.min(1, (float) (mouseX - (this.c + 4)) / (float) (this.a - 8)));
            range.set(range.minimum + Math.round(next * (float) (range.maximum - range.minimum)));
            sync();
        }
    }
}
