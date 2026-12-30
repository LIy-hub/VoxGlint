package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.tags.BlockTags;
import net.minecraft.world.level.biome.Biomes;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.LevelChunk;
import static dev.minecraftue.bridge.WaterHabitatCodec.*;

/** Client thread. Only near dirty columns. Never load chunks or classify proxy blocks as water. */
final class WaterHabitatCapture {
    private WaterHabitatCapture() {}
    private static final int VANILLA_WATER = 1;
    private static final Direction[] SIDES = {Direction.WEST, Direction.EAST, Direction.NORTH, Direction.SOUTH};

    static boolean update(int[] sites, int index, WaterGridColumn column, ClientLevel level, LevelChunk chunk,
                          PrecipitationGridStream.BiomeAt biomes) {
        int top = 0, lower = 0;
        if (!column.overflow()) {
            if (column.group() == VANILLA_WATER) top = classify(column.cell(), index, level, chunk, biomes);
            if (column.lowerGroup() == VANILLA_WATER) lower = classify(column.lower(), index, level, chunk, biomes);
        }
        boolean changed = sites[index] != top || sites[index + 256] != lower;
        sites[index] = top;
        sites[index + 256] = lower;
        return changed;
    }

    private static int classify(int cell, int index, ClientLevel level, LevelChunk chunk,
                                PrecipitationGridStream.BiomeAt biomes) {
        int height = (cell & 2047) * 64 + ((cell >>> 11) & 63);
        if (height == 0) return 0;
        int min = McWorld.minY(level);
        BlockPos p = new BlockPos(chunk.getPos().getMinBlockX() + (index & 15), min + ((height - 1) >> 6),
                chunk.getPos().getMinBlockZ() + (index >> 4));
        if (!chunk.getBlockState(p).is(Blocks.WATER)) return 0;
        BlockState above = chunk.getBlockState(p.above());
        if (WaterCapture.isIce(above)) return VALID | COVER;
        if (!above.isAir()) return 0; // e.g. existing lily pad, solid ceiling or rooted plant
        int data = VALID | FREE;
        boolean sky = (cell & (1 << 28)) != 0;
        var biome = biomes.get(chunk, p);
        if (biome != null && (biome.is(Biomes.FROZEN_OCEAN) || biome.is(Biomes.DEEP_FROZEN_OCEAN)
                || biome.is(Biomes.COLD_OCEAN) || biome.is(Biomes.DEEP_COLD_OCEAN)
                || biome.is(Biomes.FROZEN_RIVER))) data |= COLD;
        if (sky) {
            data |= SKY;
            var air = biomes.get(chunk, p.above());
            if (air != null) data |= switch (McWorld.precipitation(air.value(), p.above(), level.getSeaLevel())) {
                case NONE -> 0;
                case RAIN -> RAIN;
                case SNOW -> SNOW;
            };
        }
        int depth = (cell >>> 17) & 31;
        if (cell >= 0 && depth > 0 && p.getY() - depth >= min) {
            // Stop at the first non-water block (including submerged waterlogged coral).
            for (int i = 1; i <= depth; ++i) {
                var below = chunk.getBlockState(p.below(i));
                if (!below.is(Blocks.WATER)) {
                    data |= bed(below);
                    break;
                }
            }
        }
        int vegetation = sky ? 0 : crown(chunk, p);
        for (int side = 0; side < 4; side++) {
            BlockPos q = p.relative(SIDES[side]);
            LevelChunk near = ((q.getX() ^ p.getX()) >> 4) == 0 && ((q.getZ() ^ p.getZ()) >> 4) == 0
                    ? chunk : McChunks.loaded(level.getChunkSource(), q.getX() >> 4, q.getZ() >> 4);
            if (near == null) continue;
            var adjacent = near.getBlockState(q);
            if (WaterCapture.isIce(adjacent)) data |= 1 << (3 + side);
            if (!adjacent.isAir() && adjacent.getFluidState().isEmpty()) data |= 1 << (7 + side);
            if (adjacent.is(Blocks.SAND) || adjacent.is(Blocks.RED_SAND)) data |= SAND_BANK;
            if (vegetation != 0 || !sky) continue;
            var next = near.getBlockState(q.above());
            if (next.is(Blocks.LILY_PAD)) vegetation = PAD;
            else if (adjacent.is(Blocks.MANGROVE_ROOTS) || adjacent.is(Blocks.MUDDY_MANGROVE_ROOTS)) vegetation = ROOT;
            else if (adjacent.is(BlockTags.LOGS)) vegetation = WOOD;
            else if (next.isAir()) vegetation = crown(near, q);
        }
        return data | (vegetation << 11);
    }

    // The first non-air block must be foliage. A roof closer than the crown blocks the source.
    private static int crown(LevelChunk chunk, BlockPos base) {
        for (int dy = 2; dy <= 9; ++dy) {
            var state = chunk.getBlockState(base.above(dy));
            if (!state.isAir()) return state.is(Blocks.CHERRY_LEAVES) ? PETAL : state.is(BlockTags.LEAVES) ? LEAF : 0;
        }
        return 0;
    }

    private static int bed(BlockState block) {
        if (block.is(Blocks.SAND) || block.is(Blocks.RED_SAND)) return SAND;
        if (block.is(Blocks.MUD) || block.is(Blocks.MUDDY_MANGROVE_ROOTS)) return MUD;
        if (block.is(Blocks.GRAVEL)) return GRAVEL;
        if (block.is(Blocks.STONE) || block.is(Blocks.ANDESITE) || block.is(Blocks.GRANITE)
                || block.is(Blocks.DIORITE) || block.is(Blocks.DEEPSLATE) || block.is(Blocks.COBBLESTONE)) return ROCK;
        if (block.is(BlockTags.CORAL_BLOCKS) || block.is(BlockTags.CORALS)) return CORAL;
        return 0;
    }
}
