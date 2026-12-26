package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.BlockState;

record McTint(int kind, int rgb) {
    static McTint resolve(Minecraft minecraft, BlockState state, int index, boolean water, boolean leaves, boolean vegetation) {
        if (water) return new McTint(3, 0xffffff);
        // Birch and spruce have a constant tint even in biomes with modified foliage colours.
        if (state.is(Blocks.VINE) || leaves && !state.is(Blocks.SPRUCE_LEAVES) && !state.is(Blocks.BIRCH_LEAVES)) {
            return new McTint(2, 0xffffff);
        }
        if (state.is(Blocks.GRASS_BLOCK) || state.is(McTerrain.shortGrass()) || state.is(Blocks.TALL_GRASS)
                || state.is(Blocks.FERN) || state.is(Blocks.LARGE_FERN) || state.is(Blocks.SUGAR_CANE)) {
            return new McTint(1, 0xffffff);
        }
        int rgb = minecraft.getBlockColors().getColor(state, null, null, index);
        return new McTint(0, rgb & 0xffffff);
    }
}
