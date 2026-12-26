package dev.minecraftue.bridge;

/** The numeric operations shared with clients whose JDK predates Math.clamp and Math.ceilDiv. */
public final class BridgeMath {
    private BridgeMath() {}

    static int clamp(long value, int min, int max) {
        if (min > max) throw new IllegalArgumentException("Inverted bounds");
        return (int) Math.min(max, Math.max(min, value));
    }

    static long clamp(long value, long min, long max) {
        if (min > max) throw new IllegalArgumentException("Inverted bounds");
        return Math.min(max, Math.max(min, value));
    }

    static float clamp(float value, float min, float max) {
        if (!(min <= max) || Float.compare(min, max) > 0) throw new IllegalArgumentException("Invalid bounds");
        return Math.min(max, Math.max(min, value));
    }

    static double clamp(double value, double min, double max) {
        if (!(min <= max) || Double.compare(min, max) > 0) throw new IllegalArgumentException("Invalid bounds");
        return Math.min(max, Math.max(min, value));
    }

    static int ceilDiv(int value, int divisor) {
        int quotient = value / divisor;
        return (value ^ divisor) >= 0 && value % divisor != 0 ? quotient + 1 : quotient;
    }

    public static long ceilDiv(long value, long divisor) {
        long quotient = value / divisor;
        return (value ^ divisor) >= 0 && value % divisor != 0 ? quotient + 1 : quotient;
    }
}
