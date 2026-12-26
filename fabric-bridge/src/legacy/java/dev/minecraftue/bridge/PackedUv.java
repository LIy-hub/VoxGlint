package dev.minecraftue.bridge;

final class PackedUv {
    private PackedUv() {}

    static long pack(float u, float v) {
        return (long) Float.floatToIntBits(u) << 32 | Integer.toUnsignedLong(Float.floatToIntBits(v));
    }
    static float unpackU(long pair) { return Float.intBitsToFloat((int) (pair >>> 32)); }
    static float unpackV(long pair) { return Float.intBitsToFloat((int) pair); }
}
