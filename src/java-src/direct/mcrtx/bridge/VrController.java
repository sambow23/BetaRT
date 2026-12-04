package mcrtx.bridge;

import net.minecraft.client.Minecraft;
import org.lwjgl.input.Keyboard;
import org.lwjgl.input.Mouse;

/**
 * VR controllers as the game's own input (native vr.cpp, through OpenRemix's XR session).
 *
 * The headset places the camera natively; here the controllers become what the game already
 * reads: key and mouse button events through the input shims, and the right controller's aim
 * as the player's yaw and pitch (block picking, attacking, placing, walking direction).
 *
 * Left stick: walk (W A S D). Right stick: turns (native).
 * Right trigger: attack and mine. Left trigger: use and place. Grips: the hotbar slot to the
 * left (left grip) or right (right grip).
 * A: jump. B: sneak. X: inventory. Y: drop. Left stick click: pause and back (SteamVR keeps the
 * left menu button on some controllers; it works too where it reaches the game); held half a
 * second: BetaRT settings.
 * Right stick click: chat.
 * In a screen (a menu) the right controller points at the UI panel and its trigger clicks.
 */
public final class VrController {
    private VrController() { }

    // Vanilla key numbers (Keyboard).
    private static final int KEY_W = 17, KEY_A = 30, KEY_S = 31, KEY_D = 32, KEY_SPACE = 57, KEY_SHIFT = 42,
        KEY_E = 18, KEY_Q = 16, KEY_ESCAPE = 1;
    // Native VrButton bits.
    private static final int BUTTON_A = 1, BUTTON_B = 2, BUTTON_X = 4, BUTTON_Y = 8, BUTTON_LEFT_STICK = 16, BUTTON_RIGHT_STICK = 32, BUTTON_MENU = 64;
    private static final int KEY_T = 20;
    private static long stickSince;
    private static boolean stickHeld;
    private static final int KEY_ALT = 56, KEY_B = 48;
    private static boolean screenSent;

    /** The game (DirectGameClient.started): b1.7.3 keeps no static instance. */
    public static Minecraft game;
    private static float[] input;
    private static String sentSettings;
    private static boolean wasActive, leftGripHeld, rightGripHeld;
    private static int buttons;
    private static final boolean[] keys = new boolean[256], mouse = new boolean[2];

    /** Whether VR drives the game this frame. */
    public static boolean active() { return input != null; }
    /** The controllers as DirectBridge.vrInput gave them this frame (null: no VR). */
    public static float[] input() { return input; }
    /** Motion controls (VrMotion): the attack held until this System.nanoTime (a chop). */
    public static void holdAttack(long untilNanos) { attackHoldUntil = untilNanos; }
    private static long attackHoldUntil;

    /** Once per frame with the window's events (Display.poll). */
    // MCRTX_NATIVE_LOG: what the game receives and does, every ~3 s, in mcrtx-vr.log.
    private static java.io.PrintWriter log;
    private static int polls;
    private static void log(String line) {
        try {
            if (log == null) {
                if (McrtxRuntimeConfig.getEnvironmentValue("MCRTX_NATIVE_LOG").isEmpty()) return;
                log = new java.io.PrintWriter(new java.io.FileWriter("mcrtx-vr.log"), true);
            }
            log.println(line);
        } catch (java.io.IOException ignored) { }
    }

    public static void poll() {
        input = DirectBridge.vrInput();
        if (polls++ % 180 == 0)
            log("poll " + polls + ": input " + (input == null ? "none (bridge running " + DirectBridge.isRunning() + ")"
                : "move " + input[4] + "," + input[5] + " aim " + (input[1] != 0) + " " + input[2] + "," + input[3]
                  + " buttons " + (int) input[12]) + " game " + (game != null) + " screen "
                + (game != null && game.r != null ? game.r.getClass().getName() : "none")
                + " player " + (game != null && game.h != null) + " W " + keys[KEY_W]);
        if (input == null) {
            if (wasActive) releaseAll();
            wasActive = false;
            return;
        }
        wasActive = true;
        // The VR settings to the native side when they change (and once at the start).
        if (polls % 15 == 1) {
            String settings = McrtxSettings.vrControl();
            if (!settings.equals(sentSettings) && DirectBridge.control(11, 0, 0, 0, settings)) sentSettings = settings;
        }
        boolean inGame = game == null || game.r == null; // no screen open
        float moveX = input[4], moveY = input[5];
        float leftTrigger = input[8], rightTrigger = input[9], leftGrip = input[10], rightGrip = input[11];
        int now = (int) input[12];

        // Walking only in the world: a screen takes keys as text.
        key(KEY_W, inGame && moveY > .5f);
        key(KEY_S, inGame && moveY < -.5f);
        key(KEY_A, inGame && moveX < -.5f);
        key(KEY_D, inGame && moveX > .5f);
        key(KEY_SPACE, inGame && (now & BUTTON_A) != 0);
        key(KEY_SHIFT, inGame && (now & BUTTON_B) != 0);
        // The UI panel: the native side places it and its pointer by whether a screen is open.
        boolean screen = !inGame;
        if (screen != screenSent || polls % 60 == 0) { DirectBridge.control(12, screen ? 1 : 0, 0, 0, null); screenSent = screen; }
        // In a screen, the pointer is the cursor (the triggers click where it points).
        if (screen && input.length >= 17 && input[14] != 0)
            Mouse.vrCursor(input[15] * org.lwjgl.opengl.Display.getWidth(), (1 - input[16]) * org.lwjgl.opengl.Display.getHeight());
        // Left stick click: pause and back (Escape) on release; held half a second, the
        // BetaRT settings (Alt+B, held as the settings hotkey reads it) instead.
        boolean stick = (now & BUTTON_LEFT_STICK) != 0;
        long nanos = System.nanoTime();
        if (stick && stickSince == 0) stickSince = nanos;
        boolean settings = stick && nanos - stickSince > 500_000_000L;
        if (settings) stickHeld = true;
        key(KEY_ALT, settings);
        key(KEY_B, settings);
        boolean escape = !stick && stickSince != 0 && !stickHeld;
        if (!stick) { stickSince = 0; stickHeld = false; }
        key(KEY_ESCAPE, escape || (now & BUTTON_MENU) != 0);
        // Presses: inventory (X, also closes it), drop (Y), pause and back (menu).
        pressed(KEY_E, now, BUTTON_X);
        if (inGame) pressed(KEY_Q, now, BUTTON_Y);
        if (inGame) pressed(KEY_T, now, BUTTON_RIGHT_STICK);

        buttons = now;

        // Triggers with hysteresis.
        button(0, rightTrigger > (mouse[0] ? .4f : .6f) || System.nanoTime() < attackHoldUntil);
        button(1, leftTrigger > (mouse[1] ? .4f : .6f));

        // Hotbar: one slot per grip press (a wheel notch up is the slot to the left).
        boolean left = leftGrip > (leftGripHeld ? .4f : .6f), right = rightGrip > (rightGripHeld ? .4f : .6f);
        if (inGame && left && !leftGripHeld) Mouse.vrWheel(1);
        if (inGame && right && !rightGripHeld) Mouse.vrWheel(-1);
        leftGripHeld = left;
        rightGripHeld = right;
    }

    /**
     * After the picking: the yaw the game walks by until the next frame's aim (the tick in
     * between moves the player). Head: where the head faces; right hand: the aim's, kept.
     */
    public static void walkDirection(Minecraft game) {
        if (input == null || game == null || game.h == null || game.r != null) return;
        if (McrtxSettings.VR_WALK.get() != 0) return;
        float yaw = input[13];
        yaw += Math.round((game.h.aS - yaw) / 360f) * 360f;
        game.h.aS = game.h.aU = yaw;
    }

    /** Before the game picks what the player looks at: the right controller's aim. */
    public static void aim(Minecraft game) {
        if (input == null || input[1] == 0 || game == null || game.h == null || game.r != null) return;
        float yaw = input[2], pitch = input[3];
        // Keep the yaw continuous with the player's (vanilla never wraps it).
        float current = game.h.aS;
        yaw += Math.round((current - yaw) / 360f) * 360f;
        game.h.aS = game.h.aU = yaw;
        game.h.aT = game.h.aV = pitch;
    }

    private static void key(int key, boolean down) {
        if (keys[key] == down) return;
        keys[key] = down;
        Keyboard.vrKey(key, down);
    }
    private static void pressed(int key, int now, int bit) {
        boolean down = (now & bit) != 0, was = (buttons & bit) != 0;
        if (down && !was) { Keyboard.vrKey(key, true); Keyboard.vrKey(key, false); }
    }
    private static void button(int which, boolean down) {
        if (mouse[which] == down) return;
        mouse[which] = down;
        Mouse.vrButton(which, down);
    }
    private static void releaseAll() {
        for (int key = 0; key < keys.length; ++key) key(key, false);
        button(0, false);
        button(1, false);
        buttons = 0;
    }
}
