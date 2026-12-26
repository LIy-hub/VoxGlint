package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.world.level.BlockGetter;
import net.minecraft.world.level.EmptyBlockGetter;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.phys.Vec3;
import net.minecraft.world.phys.shapes.VoxelShape;

abstract class LegacyTerrain {
    static boolean solid(BlockState state) { return solid(state, EmptyBlockGetter.INSTANCE, BlockPos.ZERO); }
    static boolean solid(BlockState state, BlockGetter level, BlockPos pos) { return state.isSolidRender(level, pos); }
    static VoxelShape face(BlockState state, BlockGetter level, BlockPos pos, Direction face) {
        // The legacy shape getter does not apply the canOcclude guard used by face culling.
        return state.canOcclude() ? state.getFaceOcclusionShape(level, pos, face)
                : net.minecraft.world.phys.shapes.Shapes.empty();
    }
    static boolean shouldRender(BlockState state, BlockGetter level, BlockPos pos, Direction face,
                                BlockPos adjacent, BlockState neighbor) {
        return Block.shouldRenderFace(state, level, pos, face, adjacent);
    }
    static Vec3 offset(BlockState state, BlockGetter level, BlockPos pos) { return state.getOffset(level, pos); }
    static TextureAtlasSprite missing(TextureAtlas atlas) { return atlas.getSprite(net.minecraft.client.renderer.texture.MissingTextureAtlasSprite.getLocation()); }
    static BlockStateModelSet models(Minecraft mc) { return mc.getBlockRenderer().getBlockModelShaper(); }
    static boolean cutoutLeaves(Minecraft mc) { return Minecraft.useFancyGraphics(); }
    static it.unimi.dsi.fastutil.longs.Long2ObjectMap<java.util.SortedSet<net.minecraft.server.level.BlockDestructionProgress>>
    destruction(ClientLevel level) {
        return ((dev.minecraftue.bridge.mixin.DestructionAccessor) Minecraft.getInstance().levelRenderer).minecraftUe$destruction();
    }
    static net.minecraft.core.HolderLookup<Block> blockLookup() {
        return net.minecraft.core.registries.BuiltInRegistries.BLOCK.asLookup();
    }
}
