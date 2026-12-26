package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.QuadInstance;
import com.mojang.blaze3d.vertex.SheetedDecalTextureGenerator;
import com.mojang.blaze3d.vertex.VertexConsumer;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.chunk.RenderRegionCache;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.BlockGetter;
import net.minecraft.world.level.EmptyBlockGetter;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.phys.Vec3;
import net.minecraft.world.phys.shapes.VoxelShape;

final class McTerrain {
    private McTerrain() {}
    static Block shortGrass() { return Blocks.SHORT_GRASS; }
    static boolean solid(BlockState state) { return solid(state, EmptyBlockGetter.INSTANCE, BlockPos.ZERO); }
    static boolean solid(BlockState state, BlockGetter level, BlockPos pos) { return state.isSolidRender(); }
    static VoxelShape face(BlockState state, BlockGetter level, BlockPos pos, Direction face) {
        return state.getFaceOcclusionShape(face);
    }
    static boolean shouldRender(BlockState state, BlockGetter level, BlockPos pos, Direction face,
                                BlockPos adjacent, BlockState neighbor) {
        return Block.shouldRenderFace(state, neighbor, face);
    }
    static Vec3 offset(BlockState state, BlockGetter level, BlockPos pos) { return state.getOffset(pos); }
    static SheetedDecalTextureGenerator decalGenerator(VertexConsumer writer, PoseStack.Pose pose) {
        return new SheetedDecalTextureGenerator(writer, pose, 1.0f);
    }
    static void decal(VertexConsumer out, PoseStack.Pose pose, BakedQuad quad, QuadInstance instance) {
        out.putBakedQuad(pose, quad, instance);
    }
    static TextureAtlasSprite missing(TextureAtlas atlas) { return atlas.missingSprite(); }
    static BlockStateModelSet models(Minecraft mc) { return mc.getModelManager().getBlockStateModelSet(); }
    static boolean cutoutLeaves(Minecraft mc) { return mc.options.cutoutLeaves().get(); }
    static SectionCompiler compiler(Minecraft mc) {
        return new SectionCompiler(mc.options.ambientOcclusion().get(), cutoutLeaves(mc),
                models(mc), mc.getModelManager().getFluidStateModelSet(), mc.getBlockColors());
    }
    static RenderSectionRegion region(RenderRegionCache cache, ClientLevel level, SectionPos pos) {
        return cache.createRegion(level, pos.asLong());
    }
    static it.unimi.dsi.fastutil.longs.Long2ObjectMap<java.util.SortedSet<net.minecraft.server.level.BlockDestructionProgress>>
    destruction(ClientLevel level) {
        return level.destructionProgress();
    }
    static net.minecraft.core.HolderLookup<Block> blockLookup() {
        return net.minecraft.core.registries.BuiltInRegistries.BLOCK;
    }
}
