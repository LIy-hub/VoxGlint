package dev.minecraftue.bridge;

import net.minecraft.SharedConstants;
import net.minecraft.server.Bootstrap;
import net.minecraft.server.level.ChunkMap;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;

final class TestTerrain {
    static final String BLOCK_TAGS = "tags/blocks";
    static Block lamp() { return Blocks.REDSTONE_LAMP; }

    static {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
    }

    static boolean inView(int centerX, int centerZ, int radius, int x, int z) {
        // Reverse the one-column prefetch allowance on ChunkMap's longer axis.
        int dx = x - centerX, dz = z - centerZ;
        if (Math.abs(dx) >= Math.abs(dz)) x += Integer.signum(dx);
        else z += Integer.signum(dz);
        return ChunkMap.isChunkInRange(centerX, centerZ, x, z, radius);
    }
}
