package dev.minecraftue.api;

import java.util.Objects;

/** World-space Minecraft coordinates, direction as signed normalized bytes, and Q8.8 volumetric scale. */
public record Light(int localId, Kind kind, int flags, int rgb, int innerConeHalfDeg,
                    double x, double y, double z, float intensityLumens, float radiusBlocks,
                    float sourceRadiusCm, byte dirX, byte dirY, byte dirZ,
                    int outerConeHalfDeg, int volumetricScaleFixed) {
    public static final int CAST_SHADOWS = 1;
    public static final int VOLUMETRIC = 2;
    public static final int INVERSE_SQUARED = 4;

    public enum Kind {
        POINT(0), SPOT(1);
        private final int wireValue;
        Kind(int wireValue) { this.wireValue = wireValue; }
        public int wireValue() { return wireValue; }
    }

    public Light {
        Objects.requireNonNull(kind);
        if (localId == 0 || (flags & ~7) != 0 || innerConeHalfDeg < 0 || innerConeHalfDeg > 89
                || outerConeHalfDeg < 0 || outerConeHalfDeg > 89
                || (kind == Kind.SPOT && (outerConeHalfDeg < 1 || innerConeHalfDeg > outerConeHalfDeg))
                || !(Math.abs(x) <= 32_000_000 && Math.abs(y) <= 32_000_000 && Math.abs(z) <= 32_000_000
                     && intensityLumens >= 0 && intensityLumens <= 100_000 && radiusBlocks > 0 && radiusBlocks <= 128
                     && sourceRadiusCm >= 0 && sourceRadiusCm <= 200)
                || volumetricScaleFixed < 0 || volumetricScaleFixed > 65535) {
            throw new IllegalArgumentException("Invalid API light");
        }
        rgb &= 0x00FFFFFF;
    }

    /** Pair with a NO_SHADOW shade. Other nearby geometry can still cast shadows. */
    public static Light shadedLamp(int id, double x, double y, double z, int rgb, float lumens, float radiusBlocks) {
        return new Light(id, Kind.POINT, CAST_SHADOWS | INVERSE_SQUARED, rgb, 0, x, y, z, lumens,
                radiusBlocks, 0, (byte) 0, (byte) 0, (byte) 0, 0, 0);
    }
}
