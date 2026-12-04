package mcrtx.bridge;

import java.util.Map;

/**
 * The settings of main's Gameplay, Graphics and Debug categories that the direct renderer and
 * OpenRemix have, under main's keys where main has the setting.
 *
 * Those that are OpenRemix settings are applied at every launch, over the OpenRemix menu's saved
 * profile: this menu owns them. Their defaults here are OpenRemix's own, the sky's is the game's.
 */
public final class McrtxSettings {
    /** A whole number in a range, a slider. */
    public static final class Range {
        public final String key, label, unit;
        public final int minimum, maximum, initial;
        /** 1, or 100 for a value kept in hundredths. */
        public final int scale;
        private int value;
        private Choice parent;
        Range(String key, String label, String unit, int minimum, int maximum, int initial) { this(key, label, unit, minimum, maximum, initial, 1); }
        Range(String key, String label, String unit, int minimum, int maximum, int initial, int scale) {
            this.key = key; this.label = label; this.unit = unit; this.scale = scale;
            this.minimum = minimum; this.maximum = maximum; this.initial = value = initial;
        }
        Range under(Choice parent) { this.parent = parent; return this; }
        public boolean shown() { return parent == null || parent.on() && parent.shown(); }
        public float value() { return (float) get() / scale; }
        private String format(int v) { return scale == 1 ? Integer.toString(v) : McrtxRuntimeSettingFormatter.formatHundredthsValue(v); }
        public int get() { synchronized (McrtxSettingsStore.LOCK) { McrtxSettingsStore.ensureLoadedLocked(); return value; } }
        public void set(int next) {
            synchronized (McrtxSettingsStore.LOCK) {
                McrtxSettingsStore.ensureLoadedLocked();
                next = McrtxRuntimeSettingParser.clamp(next, minimum, maximum);
                if (next == value) return;
                value = next; McrtxSettingsStore.saveLocked();
            }
        }
        public String text() { return label + ": " + format(get()) + unit; }
    }

    /** One of a few values: a toggle (two) or a selector. */
    public static final class Choice {
        public final String key, label;
        /** What the menu shows, and what the file holds for each. */
        public final String[] names, stored;
        /** OpenRemix settings this one sets (null: none), and their value for each choice. */
        public final String[] config, configValues;
        private final int initial;
        private int index;
        /** The switch this one belongs to: the menu shows it only while that one is on and shown. */
        private Choice parent;
        Choice under(Choice parent) { this.parent = parent; return this; }
        public boolean shown() { return parent == null || parent.on() && parent.shown(); }
        public boolean parentOf(Object other) {
            for (Choice p = other instanceof Range ? ((Range) other).parent : ((Choice) other).parent; p != null; p = p.parent) if (p == this) return true;
            return false;
        }
        Choice(String key, String label, String[] names, String[] stored, int initial, String[] config, String[] configValues) {
            this.key = key; this.label = label; this.names = names; this.stored = stored;
            this.initial = index = initial; this.config = config; this.configValues = configValues;
        }
        public int get() { synchronized (McrtxSettingsStore.LOCK) { McrtxSettingsStore.ensureLoadedLocked(); return index; } }
        /** For a toggle: whether it is on. */
        public boolean on() { return "1".equals(stored[get()]); }
        public boolean toggle() { return names.length == 2; }
        public void cycle(int direction) {
            synchronized (McrtxSettingsStore.LOCK) {
                McrtxSettingsStore.ensureLoadedLocked();
                index = ((index + (direction < 0 ? -1 : 1)) % names.length + names.length) % names.length;
                McrtxSettingsStore.saveLocked();
            }
        }
        /** The value of the OpenRemix settings for the current choice; null without any. */
        public String configValue() { return config == null ? null : configValues[get()]; }
        public String text() { return label + ": " + names[get()]; }
    }

    private static final String[] ON_OFF = {"OFF", "ON"}, ON_OFF_STORED = {"0", "1"};
    private static Choice toggle(String key, String label, boolean initial) {
        return new Choice(key, label, ON_OFF, ON_OFF_STORED, initial ? 1 : 0, null, null);
    }
    private static Choice configToggle(String key, String label, boolean initial, String config) {
        return new Choice(key, label, ON_OFF, ON_OFF_STORED, initial ? 1 : 0, new String[] {config}, ON_OFF_STORED);
    }

    // Gameplay.
    public static final Range GAMEPLAY_FOV = new Range("MCRTX_GAMEPLAY_FOV", "FOV", "", 30, 120, 70);
    public static final Range VIEW_MODEL_FOV = new Range("MCRTX_VIEWMODEL_FOV", "Hand FOV", "", 30, 120, 70);

    // Graphics. Main's upscaler types: 0 none, 1 DLSS, 3 TAA-U (here FSR 3.1, OpenRemix's own temporal upscaler), 4 XeSS.
    public static final Choice UPSCALER = new Choice("MCRTX_UPSCALER_TYPE", "Upscaler",
        new String[] {"None", "DLSS", "FSR 3.1", "XeSS"}, new String[] {"0", "1", "3", "4"}, 1,
        new String[] {"rtx.native.pathtrace.upscaler"}, new String[] {"off", "dlss", "fsr31", "xess"});
    public static final Choice UPSCALER_PRESET = new Choice("MCRTX_UPSCALER_PRESET", "Preset",
        new String[] {"Native AA", "Quality", "Balanced", "Performance", "Ultra Performance"},
        new String[] {"native-aa", "quality", "balanced", "performance", "ultra-performance"}, 3,
        new String[] {"rtx.native.pathtrace.dlssQuality", "rtx.native.pathtrace.fsrQuality", "rtx.native.pathtrace.xessQuality"},
        new String[] {"native-aa", "quality", "balanced", "performance", "ultra-performance"});
    public static final Choice RAY_RECONSTRUCTION = configToggle("MCRTX_RAY_RECONSTRUCTION_ENABLED", "Ray Reconstruction", true,
        "rtx.native.pathtrace.dlssRayReconstruction");
    /** Main's Remix atmosphere and clouds: here OpenRemix's NUMOS sky. */
    public static final Choice SKY = new Choice("MCRTX_REMIX_ATMOSPHERE_CLOUDS_ENABLED", "Sky",
        new String[] {"Vanilla", "NUMOS"}, ON_OFF_STORED, 0,
        new String[] {"rtx.native.sky.enabled"}, ON_OFF_STORED);
    public static final Choice GAME_RAIN = toggle("MCRTX_GAME_RAIN_PARTICLES_ENABLED", "Game Rain", true);
    public static final Choice AERIAL_PERSPECTIVE = configToggle("MCRTX_AERIAL_PERSPECTIVE_ENABLED", "Aerial Perspective", true,
        "rtx.atmosphere.aerialPerspective").under(SKY);
    // The NUMOS sky's own settings: in the menu only under it.
    /** The NUMOS haze's world scale: a block counts as 1 / scale metres of air. */
    public static final Choice AERIAL_PERSPECTIVE_STRENGTH = new Choice("MCRTX_AERIAL_PERSPECTIVE_STRENGTH", "  Haze Strength",
        new String[] {"1x", "2x", "5x", "10x", "20x"},
        new String[] {"1", "0.5", "0.2", "0.1", "0.05"}, 3,
        new String[] {"rtx.atmosphere.hazeWorldScale"}, new String[] {"1", "0.5", "0.2", "0.1", "0.05"}).under(AERIAL_PERSPECTIVE);
    public static final Choice AERIAL_PERSPECTIVE_SHADOW = configToggle("MCRTX_AERIAL_PERSPECTIVE_SCENE_SHADOW", "  Haze Shadowing", true,
        "rtx.atmosphere.aerialPerspectiveSceneShadow").under(AERIAL_PERSPECTIVE);

    // Debug.
    public static final Choice DYNAMIC_ENTITIES = toggle("MCRTX_DYNAMIC_ENTITY_RENDERING_ENABLED", "Dynamic Entities", true);
    public static final Choice LIVING_ENTITIES = toggle("MCRTX_LIVING_ENTITY_RENDERING_ENABLED", "Living Entities", true);
    public static final Choice ITEM_ENTITIES = toggle("MCRTX_ITEM_ENTITY_RENDERING_ENABLED", "Item Entities", true);

    /**
     * The player's own body as OpenRemix's third-person player model: unseen by the camera, in
     * reflections and bounced light, and with rtx.native.pathtrace.playerModelShadows casting shadows.
     */
    public static final Choice PLAYER_SHADOWS = configToggle("MCRTX_PLAYER_SHADOWS_ENABLED", "First-Person Player Shadows", true,
        "rtx.native.pathtrace.playerModelShadows");
    public static final Choice FIRST_PERSON_BODY = toggle("MCRTX_FIRST_PERSON_BODY_ENABLED", "First-Person Player Body", false);
    /** Where the eye is in the body, in hundredths of a block: the body is moved the other way. */
    public static final Range FIRST_PERSON_BODY_CAMERA_HEIGHT = new Range("MCRTX_FIRST_PERSON_BODY_CAMERA_HEIGHT", "Body Camera Height", "", -100, 100, 0, 100).under(FIRST_PERSON_BODY);
    public static final Range FIRST_PERSON_BODY_CAMERA_FORWARD = new Range("MCRTX_FIRST_PERSON_BODY_CAMERA_FORWARD", "Body Camera Forward", "", -100, 100, 0, 100).under(FIRST_PERSON_BODY);
    public static final Choice HELD_TORCH_LIGHTS = toggle("MCRTX_HELD_TORCH_LIGHTS_ENABLED", "Held Torch Lights", true);
    public static final Choice LIGHT_LEVEL_OVERLAY = toggle("MCRTX_LIGHT_LEVEL_OVERLAY_ENABLED", "Light Level Overlay", false);
    public static final Choice BLOCK_OUTLINE = toggle("MCRTX_BLOCK_OUTLINE_ENABLED", "Block Outline", true);
    /** Main's styles: 0 subtle, 1 bold, 2 solid fill, 3 glow, 4 RGB, 5 thin. */
    public static final Choice BLOCK_OUTLINE_STYLE = new Choice("MCRTX_BLOCK_OUTLINE_STYLE", "Outline Style",
        new String[] {"Subtle", "Thin", "Bold", "Glow", "RGB", "Solid Fill"}, new String[] {"0", "5", "1", "3", "4", "2"}, 2, null, null).under(BLOCK_OUTLINE);
    public static final Range BLOCK_OUTLINE_INTENSITY = new Range("MCRTX_BLOCK_OUTLINE_EMISSIVE_INTENSITY", "Outline Intensity", "", 0, 1000, 450, 100).under(BLOCK_OUTLINE);
    public static int blockOutlineStyle() { return Integer.parseInt(BLOCK_OUTLINE_STYLE.stored[BLOCK_OUTLINE_STYLE.get()]); }

    // VR (VrController, the native VR module): in the menu only while VR is active.
    public static final Choice VR_WALK = new Choice("MCRTX_VR_WALK", "Walk Direction",
        new String[] {"Head", "Right Hand"}, new String[] {"head", "hand"}, 0, null, null);
    /**
     * The headset's render resolution: OpenRemix's center view at this fraction of the eyes'
     * pixel density (Window: the desktop window's size, as without it).
     */
    public static final Choice VR_RESOLUTION = new Choice("MCRTX_VR_RESOLUTION", "Resolution",
        new String[] {"Window", "50%", "75%", "100%", "125%", "150%"}, new String[] {"0", "0.5", "0.75", "1", "1.25", "1.5"}, 3,
        new String[] {"rtx.native.xr.resolution"}, new String[] {"0", "0.5", "0.75", "1", "1.25", "1.5"});
    /** Swinging the right hand attacks and mines, pushing it into doors and levers uses them (VrMotion). */
    public static final Choice VR_MOTION = toggle("MCRTX_VR_MOTION", "Motion Controls", true);
    /** How fast a swing has to be, meters per second. */
    public static final Range VR_SWING_SPEED = new Range("MCRTX_VR_SWING_SPEED", "Swing Speed", " m/s", 50, 400, 150, 100).under(VR_MOTION);
    /** Where the UI (HUD and menus) is in the headset. */
    public static final Choice VR_MENU = new Choice("MCRTX_VR_MENU", "Menu Position",
        new String[] {"Left Hand", "In Front"}, new String[] {"hand", "front"}, 0, null, null);
    public static final Choice VR_TURN = new Choice("MCRTX_VR_TURN", "Turning",
        new String[] {"Snap", "Smooth"}, new String[] {"snap", "smooth"}, 0, null, null);
    public static final Range VR_SNAP_ANGLE = new Range("MCRTX_VR_SNAP_ANGLE", "Snap Angle", " deg", 10, 90, 30);
    public static final Range VR_SMOOTH_SPEED = new Range("MCRTX_VR_SMOOTH_SPEED", "Smooth Turn Speed", " deg/s", 30, 360, 120);
    public static final Range VR_HAND_YAW = new Range("MCRTX_VR_HAND_YAW", "Hand Yaw", " deg", -180, 180, -90);
    public static final Range VR_HAND_PITCH = new Range("MCRTX_VR_HAND_PITCH", "Hand Pitch", " deg", -180, 180, 0);
    public static final Range VR_HAND_ROLL = new Range("MCRTX_VR_HAND_ROLL", "Hand Roll", " deg", -180, 180, 0);
    public static final Range VR_HAND_SIZE = new Range("MCRTX_VR_HAND_SIZE", "Hand Size", "", 10, 150, 50, 100);
    public static final Range VR_HAND_X = new Range("MCRTX_VR_HAND_X", "Hand Right", " cm", -50, 50, 0);
    public static final Range VR_HAND_Y = new Range("MCRTX_VR_HAND_Y", "Hand Up", " cm", -50, 50, 0);
    public static final Range VR_HAND_Z = new Range("MCRTX_VR_HAND_Z", "Hand Back", " cm", -50, 50, 0);
    /** What the native VR module takes (renderer control 11). */
    public static String vrControl() {
        return VR_HAND_X.get() / 100f + "," + VR_HAND_Y.get() / 100f + "," + VR_HAND_Z.get() / 100f + ","
            + VR_HAND_YAW.get() + "," + VR_HAND_PITCH.get() + "," + VR_HAND_ROLL.get() + "," + VR_HAND_SIZE.value() + ","
            + VR_TURN.get() + "," + VR_SNAP_ANGLE.get() + "," + VR_SMOOTH_SPEED.get() + "," + VR_MENU.get();
    }

    public static final Object[] GAMEPLAY = {GAMEPLAY_FOV, VIEW_MODEL_FOV, PLAYER_SHADOWS, FIRST_PERSON_BODY,
        FIRST_PERSON_BODY_CAMERA_HEIGHT, FIRST_PERSON_BODY_CAMERA_FORWARD, HELD_TORCH_LIGHTS,
        LIGHT_LEVEL_OVERLAY, BLOCK_OUTLINE, BLOCK_OUTLINE_STYLE, BLOCK_OUTLINE_INTENSITY};
    public static final Object[] GRAPHICS = {UPSCALER, UPSCALER_PRESET, RAY_RECONSTRUCTION, SKY, GAME_RAIN,
        AERIAL_PERSPECTIVE, AERIAL_PERSPECTIVE_STRENGTH, AERIAL_PERSPECTIVE_SHADOW};
    public static final Object[] DEBUG = {DYNAMIC_ENTITIES, LIVING_ENTITIES, ITEM_ENTITIES};
    public static final Object[] VR = {VR_RESOLUTION, VR_WALK, VR_MENU, VR_MOTION, VR_SWING_SPEED, VR_TURN, VR_SNAP_ANGLE, VR_SMOOTH_SPEED, VR_HAND_YAW, VR_HAND_PITCH,
        VR_HAND_ROLL, VR_HAND_SIZE, VR_HAND_X, VR_HAND_Y, VR_HAND_Z};
    private static final Object[][] ALL = {GAMEPLAY, GRAPHICS, DEBUG, VR};

    private McrtxSettings() {
    }

    static void loadLocked(Map<String, String> fileValues) {
        for (Object[] category : ALL) for (Object item : category) {
            if (item instanceof Range) {
                Range range = (Range) item;
                range.value = McrtxRuntimeSettingParser.readScaledIntSetting(fileValues, range.key, range.initial, range.minimum, range.maximum, range.scale);
            } else {
                Choice choice = (Choice) item;
                String configured = McrtxRuntimeSettingParser.readConfiguredValue(fileValues, choice.key);
                choice.index = choice.initial;
                if (configured == null || configured.trim().isEmpty()) continue;
                configured = configured.trim();
                for (int i = 0; i < choice.stored.length; ++i) {
                    boolean flag = choice.stored[i].equals("0") || choice.stored[i].equals("1");
                    // Main wrote its switches as any truthy word.
                    if (choice.stored[i].equalsIgnoreCase(configured)
                        || flag && choice.stored.length == 2 && McrtxRuntimeConfig.isTruthyValue(configured) == choice.stored[i].equals("1")) {
                        choice.index = i; break;
                    }
                }
            }
        }
    }

    static void writeLocked(Map<String, String> fileValues) {
        for (Object[] category : ALL) for (Object item : category) {
            if (item instanceof Range) fileValues.put(((Range) item).key, ((Range) item).format(((Range) item).value));
            else {
                Choice choice = (Choice) item;
                fileValues.put(choice.key, choice.stored[choice.index]);
            }
        }
    }
}
