import mcrtx.bridge.DirectBridge;
import mcrtx.bridge.McrtxSettings;
import mcrtx.bridge.VrController;
import mcrtx.render.DirectRenderer;
import net.minecraft.client.Minecraft;

import java.util.List;

/**
 * VR motion controls (the VR tab's Motion Controls), with the right hand: what its fist
 * (or a held tool's head) passes through between frames.
 *
 * - Swung through a mob faster than the Swing Speed: one attack.
 * - Swung through a block as fast: a chop, the attack held on that block for a few
 *   ticks (vanilla's mining: its speed, tools, creative breaking).
 * - Pushed into a door, trapdoor, lever or button: used once (as a right click).
 * - Food brought to the mouth: eaten (b1.7.3 eats at once, as a right click in the air).
 *
 * Chops on one block within KEEP_NANOS of each other keep its mining progress (the
 * controller's reset waits: keepMining, patched in).
 *
 * Each through the game's own clicks with the struck thing as what the player looks
 * at. A swing counts once; the hand slows to half the speed before the next. The
 * controller buzzes on each. The buttons work as without it.
 */
final class VrMotion {
    private VrMotion() { }

    // Vanilla block ids: wooden door, lever, stone button, trapdoor.
    private static final int DOOR = 64, LEVER = 69, BUTTON = 77, TRAPDOOR = 96;
    private static final long CHOP_NANOS = 250_000_000L; // the attack held per chop (5 ticks)
    private static final long KEEP_NANOS = 1_500_000_000L; // a chop's progress kept for the next
    private static long keepUntil;
    private static boolean nearMouth;
    private static long ateAt;

    private static double lastX, lastY, lastZ;
    private static long lastNanos;
    private static boolean tracking, swingArmed = true, touching;
    private static int touchX, touchY, touchZ;
    // The block being chopped: the game looks at it while the chop's attack is held.
    private static vf chopping, chopTarget;
    private static long chopUntil;

    /** The survival controllers' progress reset (patched): skipped between chops. */
    public static boolean keepMining() { return System.nanoTime() < keepUntil; }

    /** After the game picks what the player looks at (DirectGameClient.render), once a frame. */
    static void update(Minecraft game) {
        float[] in = VrController.input();
        boolean usable = in != null && in.length >= 24 && in[17] != 0 && McrtxSettings.VR_MOTION.on()
            && game != null && game.h != null && game.f != null && game.c != null && game.r == null;
        if (!usable) {
            tracking = false;
            touching = false;
            nearMouth = false;
            keepUntil = 0;
            endChop();
            return;
        }
        long now = System.nanoTime();
        // A broken block ends its session.
        if (now < keepUntil && chopTarget != null && game.f.a(chopTarget.b, chopTarget.c, chopTarget.d) == 0) keepUntil = 0;
        // The chop's block stays what the player looks at while its attack is held.
        if (chopping != null) {
            if (now < chopUntil && game.f.a(chopping.b, chopping.c, chopping.d) != 0) game.y = chopping;
            else endChop();
        }

        // The fist, or a held tool's head along the hand.
        iz held = game.h.c.b();
        boolean tool = held != null && held.c >= 256 && held.c < gm.c.length && gm.c[held.c] != null && gm.c[held.c].b();
        double reach = tool ? .45 : .08;
        double[] camera = DirectRenderer.cameraPosition();
        // Food at the mouth (a little below and in front of the eyes): eaten, once per
        // approach and at most every 0.6 s.
        if (in.length >= 28 && in[24] != 0) {
            double mx = in[25], my = in[26] - .08, mz = in[27];
            double hx = in[18] - mx, hy = in[19] - my, hz = in[20] - mz;
            boolean near = hx * hx + hy * hy + hz * hz < .2 * .2;
            if (near && !nearMouth && held != null && held.c < gm.c.length && gm.c[held.c] instanceof yw && now - ateAt > 600_000_000L) {
                click(game, null, 1);
                ateAt = now;
                buzz(.5f, .12f);
            }
            nearMouth = near;
        }
        double x = camera[0] + in[18] + in[21] * reach;
        double y = camera[1] + in[19] + in[22] * reach;
        double z = camera[2] + in[20] + in[23] * reach;
        double seconds = (now - lastNanos) / 1e9;
        lastNanos = now;
        if (!tracking || seconds <= 0 || seconds > .25) {
            lastX = x; lastY = y; lastZ = z;
            tracking = true;
            return;
        }
        double dx = x - lastX, dy = y - lastY, dz = z - lastZ;
        double speed = Math.sqrt(dx * dx + dy * dy + dz * dz) / seconds;
        double fromX = lastX, fromY = lastY, fromZ = lastZ;
        lastX = x; lastY = y; lastZ = z;
        double swing = McrtxSettings.VR_SWING_SPEED.value();
        if (speed < swing * .5) swingArmed = true;
        boolean swung = swingArmed && speed >= swing;

        // A mob in the swing's path.
        if (swung) {
            sn mob = entityOnPath(game, fromX, fromY, fromZ, x, y, z);
            if (mob != null) {
                click(game, new vf(mob), 0);
                swingArmed = false;
                buzz(.9f, .07f);
                return;
            }
        }
        // The first block on the path (rayTraceBlocks moves its first vector: fresh ones).
        vf block = game.f.a(bt.a(fromX, fromY, fromZ), bt.a(x, y, z));
        if (block == null || block.a != jg.a) {
            touching = false;
            return;
        }
        int id = game.f.a(block.b, block.c, block.d);
        if (id == DOOR || id == LEVER || id == BUTTON || id == TRAPDOOR) {
            boolean same = touching && touchX == block.b && touchY == block.c && touchZ == block.d;
            if (!same && speed > .25) {
                click(game, block, 1);
                buzz(.45f, .04f);
            }
            touching = true;
            touchX = block.b; touchY = block.c; touchZ = block.d;
            return;
        }
        touching = false;
        if (swung) {
            // A chop: the attack held on this block (VrController holds the button).
            chopping = block;
            chopTarget = block;
            chopUntil = now + CHOP_NANOS;
            keepUntil = now + KEEP_NANOS;
            game.y = block;
            VrController.holdAttack(chopUntil);
            swingArmed = false;
            buzz(.6f, .05f);
        }
    }

    private static void endChop() {
        if (chopping == null) return;
        chopping = null;
        VrController.holdAttack(0);
    }

    /** The nearest mob whose box the segment passes through (or the tip is inside). */
    private static sn entityOnPath(Minecraft game, double fx, double fy, double fz, double tx, double ty, double tz) {
        eq area = eq.a(Math.min(fx, tx), Math.min(fy, ty), Math.min(fz, tz), Math.max(fx, tx), Math.max(fy, ty), Math.max(fz, tz)).b(1, 1, 1);
        List<?> found = game.f.b(game.h, area);
        bt from = bt.a(fx, fy, fz), to = bt.a(tx, ty, tz);
        sn best = null;
        double nearest = Double.MAX_VALUE;
        for (Object item : found) {
            sn entity = (sn) item;
            if (!entity.h_() || entity == game.h.aH) continue; // not hittable, or the player's mount
            float border = entity.m_();
            eq box = entity.aW.b(border, border, border);
            vf through = box.a(from, to);
            boolean inside = box.a(to);
            if (through == null && !inside) continue;
            double distance = through == null ? 0 : (through.f.a - fx) * (through.f.a - fx) + (through.f.b - fy) * (through.f.b - fy) + (through.f.c - fz) * (through.f.c - fz);
            if (distance < nearest) { nearest = distance; best = entity; }
        }
        return best;
    }

    /** The game's click (0 attack, 1 use) with `target` as what the player looks at. */
    private static void click(Minecraft game, vf target, int button) {
        vf looked = game.y;
        game.y = target;
        game.a(button);
        game.y = looked;
    }

    private static void buzz(float amplitude, float seconds) {
        DirectBridge.control(13, 1, amplitude, seconds, null);
    }
}
