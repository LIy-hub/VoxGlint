package dev.minecraftue.bridge;

import net.minecraft.client.particle.BubbleParticle;
import net.minecraft.client.particle.SplashParticle;
import net.minecraft.client.particle.SuspendedParticle;
import net.minecraft.client.particle.WaterDropParticle;

/** Temporary light-coordinate metadata only for the bridge's own particle pass. */
public final class ParticleLighting {
    private ParticleLighting() {}

    private static volatile Thread captureThread;

    static void begin() { captureThread = Thread.currentThread(); }
    static void end() { captureThread = null; }
    public static boolean capturing() { return captureThread == Thread.currentThread(); }

    // Only the bridge's private extraction passes this marker through the
    // high byte of the sky lane. VertexSink removes it before packing light.
    public static final int SPLASH = 0xb1;
    public static final int BUBBLE = 0xb2;

    // Local size controls. Neither marker replaces the overlay on the wire.
    static final int SUSPENDED = 0xb3;
    static final int RAIN = 0xb4;

    // Only vanilla entry spray and ordinary bubbles have local substitutes.
    // Do not classify rain, bubble columns or modded subclasses by ancestry.
    public static int tagWater(int light, Class<?> type) {
        if (type == SplashParticle.class) return water(light, SPLASH);
        if (type == BubbleParticle.class) return water(light, BUBBLE);
        if (type == SuspendedParticle.class) return water(light, SUSPENDED);
        if (type == WaterDropParticle.class) return water(light, RAIN);
        return light;
    }

    static int water(int light, int kind) {
        return (light & 0x00ffffff) | (kind << 24);
    }

    // Vanilla uses the low byte of each 16-bit light coordinate. Keep both intact.
    public static int tag(int light, int ambient, boolean fire) {
        int block = light & 255;
        int boost = Math.max(0, block - (ambient & 255));
        int weight = fire || (block >= 240 && boost >= 64) ? 255 : Math.min(255, boost * 255 / 240);
        return (light & ~0xff00) | (weight << 8);
    }
}
