package dev.minecraftue.bridge;

import it.unimi.dsi.fastutil.longs.Long2IntOpenHashMap;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.BlockGetter;
import net.minecraft.world.level.material.FluidState;

/** Section-local cache, keyed by world corner so neighboring snapshots agree at shared edges. */
final class LavaFlow {
    private final Long2IntOpenHashMap corners = new Long2IntOpenHashMap();
    private final BlockGetter region;

    private final FluidProfiles profiles;

    LavaFlow(BlockGetter region) {
        this(region, FluidProfiles.EMPTY);
    }

    LavaFlow(BlockGetter region, FluidProfiles profiles) {
        this.profiles = profiles;
        this.region = region;
    }

    private boolean isLava(FluidState fluid) {
        return profiles.molten(fluid) || (McBlockShading.lava(fluid) && !profiles.captured(fluid));
    }

    private boolean falling(FluidState fluid) {
        return isLava(fluid) && McBlockShading.falling(fluid);
    }

    int corner(BlockPos base, float x, float y, float z) {
        int cx = base.getX() + Math.round(x);
        int cy = base.getY() + (int)Math.floor(y + .005f);
        int cz = base.getZ() + Math.round(z);
        long key = BlockPos.asLong(cx, cy, cz);
        int packed = corners.get(key);
        if (packed != 0) return packed;

        double vx = 0, vz = 0;
        int count = 0, depth = 0, impact = 0;
        for (int dx = -1; dx <= 0; dx++) {
            for (int dz = -1; dz <= 0; dz++) {
                BlockPos pos = new BlockPos(cx + dx, cy, cz + dz);
                FluidState fluid = region.getFluidState(pos);
                if (!isLava(fluid)) continue;
                var velocity = fluid.getFlow(region, pos);
                vx += velocity.x;
                vz += velocity.z;
                count++;
                boolean jet = falling(fluid);
                if (!jet && !falling(region.getFluidState(pos.above()))) continue;
                // The 3x3x3 compile snapshot has a 16-block halo. Reach terminal speed within it.
                int above = 0;
                while (above < 11 && falling(region.getFluidState(pos.above(above + 1)))) above++;
                if (jet) above++;
                depth = Math.max(depth, above);
                if (!jet || !falling(region.getFluidState(pos.below()))) impact = 254;
                else if (!falling(region.getFluidState(pos.below(2)))) impact = Math.max(impact, 96);
            }
        }
        // UE horizontal axes are +Z,-X. A=255 is reserved for legacy vertex tint.
        double scale = 127.0 / Math.max(count, 1);
        packed = (128 + (int)Math.round(vz * scale)) << 24 | (128 - (int)Math.round(vx * scale)) << 16
                | (depth * 21) << 8 | impact;
        corners.put(key, packed);
        return packed;
    }
}
