package dev.minecraftue.bridge;

import net.minecraft.client.renderer.block.model.BakedQuad;
import net.minecraft.client.resources.model.BakedModel;
import net.minecraft.core.Direction;
import net.minecraft.util.RandomSource;
import net.minecraft.world.level.block.state.BlockState;

import java.util.List;

/** Snapshot the choice of weighted model just once per block, before any neighbour queries. */
final class LegacyPart {
    private final BakedModel model;
    private final BlockState state;
    private final RandomSource random;
    private final long seed;

    LegacyPart(BakedModel model, BlockState state, RandomSource random, long seed) {
        this.model = model;
        this.state = state;
        this.random = random;
        this.seed = seed;
    }
    List<BakedQuad> getQuads(Direction face) {
        random.setSeed(seed);
        return model.getQuads(state, face, random);
    }
}
