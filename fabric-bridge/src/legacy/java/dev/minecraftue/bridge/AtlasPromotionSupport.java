package dev.minecraftue.bridge;

/** Preserve the pre-A0 behavior on legacy adapters until their native probes
 * are separately validated (legacy stitcher requested mip and min atlas edges).
 */
final class AtlasPromotionSupport {
    static boolean supported() { return false; }
    static AtlasPromotionBudget.Probe probe(int mipLevel, int maxEdge) {
        throw new UnsupportedOperationException("Legacy native stitch dry run not qualified");
    }
}
