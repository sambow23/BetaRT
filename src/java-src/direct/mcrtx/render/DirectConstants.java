package mcrtx.render;

/** Stable category bits from remix_c.h (Remix 0.1003). */
public final class DirectConstants {
    public static final int SKY = 1 << 2;
    public static final int VIEW_MODEL = 1 << 26;
    /** Not Remix's: the VR left hand (native places it at the left grip and clears it). */
    public static final int VR_LEFT_HAND = 1 << 30;
    private DirectConstants() { }
}
