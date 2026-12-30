package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.BufferBuilder;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.chunk.RenderChunkRegion;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.resources.ResourceLocation;
import net.minecraft.world.level.BlockAndTintGetter;
import net.minecraft.world.level.ColorResolver;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.lighting.LevelLightEngine;
import net.minecraft.world.level.material.FluidState;

/** MI 1.8.x stores tank fluids in non-flowing blocks with an air model. Render only exposed surfaces. */
final class FluidBlockProxy {
    private static final Direction[] FACES = Direction.values();
    private static final ResourceLocation WATER = new ResourceLocation("minecraft", "block/water_still");
    private static final ResourceLocation LAVA = new ResourceLocation("minecraft", "block/lava_still");
    // Corners are encoded as x | y<<1 | z<<2, in Direction.get3DDataValue() order.
    private static final int[][] CORNERS = {{0,1,5,4}, {2,6,7,3}, {0,2,3,1}, {4,5,7,6}, {0,4,6,2}, {1,3,7,5}};

    /** MI blocks occlude the adjacent wall in vanilla's model tessellator despite
     * their air model. Expose the fluid boundary to face culling and AO without
     * modifying the chunk, block collisions, or the native model capture. */
    record ModelView(RenderChunkRegion region, FluidProfiles profiles) implements BlockAndTintGetter {
        @Override public BlockState getBlockState(BlockPos pos) {
            BlockState state = region.getBlockState(pos);
            var proxy = profiles.proxy(state);
            if (proxy == null) return state;
            return (proxy.family() == 2 ? Blocks.WATER : Blocks.LAVA).defaultBlockState();
        }

        @Override public FluidState getFluidState(BlockPos pos) { return profiles.at(region, pos); }
        @Override public BlockEntity getBlockEntity(BlockPos pos) { return region.getBlockEntity(pos); }
        @Override public float getShade(Direction face, boolean shade) { return region.getShade(face, shade); }
        @Override public LevelLightEngine getLightEngine() { return region.getLightEngine(); }
        @Override public int getBlockTint(BlockPos pos, ColorResolver resolver) { return region.getBlockTint(pos, resolver); }
        @Override public int getHeight() { return region.getHeight(); }
        @Override public int getMinBuildHeight() { return region.getMinBuildHeight(); }
    }

    static void emit(RenderChunkRegion region, BlockPos pos, BlockState state, BufferBuilder out, boolean water, FluidProfiles profiles) {
        TextureAtlasSprite sprite = null;
        for (Direction face : FACES) {
            BlockPos next = pos.relative(face);
            var neighbor = region.getBlockState(next);
            if (neighbor.getBlock() == state.getBlock()) continue;
            var other = profiles.proxy(neighbor);
            // Only one material may own a shared interface. Molten beats transparent;
            // registry order breaks ties independently of section compilation order.
            if (other != null) {
                var current = profiles.proxy(state);
                if (current.family() < other.family() || (current.family() == other.family()
                        && current.id().compareTo(other.id()) > 0)) continue;
            } else if (neighbor.isSolidRender(region, next)) continue;
            if (sprite == null) sprite = Minecraft.getInstance().getTextureAtlas(TextureAtlas.LOCATION_BLOCKS)
                    .apply(water ? WATER : LAVA);
            int light = LevelRenderer.getLightColor(region,next);
            int[] corners = CORNERS[face.get3DDataValue()];
            // Both materials are back-face culled. Without the reverse face a
            // spectator inside molten redstone sees the sky through an opaque surface.
            for (int side=0; side<2; ++side) {
                int sign = side == 0 ? 1 : -1;
                for (int k=0;k<4;k++) {
                    int i = side == 0 ? k : 3-k;
                    int v = corners[i];
                    out.vertex((pos.getX()&15)+(v&1), (pos.getY()&15)+(v>>1&1), (pos.getZ()&15)+(v>>2))
                        .color(255,255,255,255).uv(i<2 ? sprite.getU0() : sprite.getU1(),
                            i==0 || i==3 ? sprite.getV0() : sprite.getV1()).uv2(light)
                        .normal(sign*face.getStepX(),sign*face.getStepY(),sign*face.getStepZ()).endVertex();
                }
            }
        }
    }
}
