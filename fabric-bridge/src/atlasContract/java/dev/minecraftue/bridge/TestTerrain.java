package dev.minecraftue.bridge;

import net.minecraft.server.level.ChunkTrackingView;
import net.minecraft.world.level.block.Block;

final class TestTerrain {
    static final String BLOCK_TAGS = "tags/block";
    static Block lamp() { return McWorld.block(McResources.vanilla("waxed_oxidized_copper_bulb")); }

    static boolean inView(int centerX, int centerZ, int radius, int x, int z) {
        return ChunkTrackingView.isInViewDistance(centerX, centerZ, radius, x, z);
    }
}
