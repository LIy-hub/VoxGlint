package dev.minecraftue.bridge;

import net.minecraft.client.renderer.ItemBlockRenderTypes;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.block.dispatch.BlockStateModel;
import net.minecraft.client.renderer.block.dispatch.BlockStateModelPart;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.Direction;
import net.minecraft.util.RandomSource;
import net.minecraft.world.level.block.state.BlockState;
import org.joml.Vector3f;
import org.joml.Vector3fc;

import java.util.List;

final class McQuads {
    static final int CORNERS = 4;
    private McQuads() {}

    // Legacy models encode the material in the quad and optional block light in the vertex lightmap.
    record Material(BakedQuad quad) {
        TextureAtlasSprite sprite() { return quad.getSprite(); }
        boolean isTinted() { return quad.isTinted(); }
        int tintIndex() { return quad.getTintIndex(); }
        int lightEmission() {
            int[] data = quad.getVertices();
            int step = data.length / CORNERS;
            int level = 0;
            for (int v = 0; v < CORNERS; v++) level = Math.max(level, data[v * step + 6] >> 4 & 15);
            return level;
        }
    }
    static Material material(BakedQuad quad) { return new Material(quad); }
    static Direction direction(BakedQuad quad) { return quad.getDirection(); }
    static long uv(BakedQuad quad, int vertex) {
        int[] data = quad.getVertices();
        int base = vertex * (data.length / CORNERS);
        return ((long) data[base + 4] << 32) | Integer.toUnsignedLong(data[base + 5]);
    }
    static Vector3fc position(BakedQuad quad, int vertex) {
        int[] data = quad.getVertices();
        int base = vertex * (data.length / CORNERS);
        return new Vector3f(Float.intBitsToFloat(data[base]), Float.intBitsToFloat(data[base + 1]),
                Float.intBitsToFloat(data[base + 2]));
    }
    static boolean animated(TextureAtlasSprite sprite) {
        var contents = sprite.contents();
        return contents.getUniqueFrames().limit(2).count() > 1;
    }
    static ChunkSectionLayer layer(BakedQuad quad, BlockState state) { return ItemBlockRenderTypes.getChunkRenderType(state); }
    static BlockStateModel model(BlockStateModelSet models, BlockState state) { return models.getBlockModel(state); }
    static BlockStateModel missing(BlockStateModelSet models) { return models.getModelManager().getMissingModel(); }
    static TextureAtlasSprite particle(BlockStateModel model) { return model.getParticleIcon(); }
    static void collect(BlockStateModelSet models, BlockState state, RandomSource random, long seed, List<BlockStateModelPart> parts) {
        parts.add(new LegacyPart(model(models, state), state, random, seed));
    }
    static BakedQuad withUv(BakedQuad quad, long[] uv) {
        int[] data = quad.getVertices().clone();
        for (int i = 0; i < CORNERS; i++) {
            int base = i * (data.length / CORNERS);
            data[base + 4] = (int) (uv[i] >>> 32);
            data[base + 5] = (int) uv[i];
        }
        return new BakedQuad(data, quad.getTintIndex(), quad.getDirection(), quad.getSprite(), quad.isShade());
    }
    static BakedQuad reverse(BakedQuad quad) {
        int[] data = quad.getVertices();
        int[] reversed = new int[data.length];
        int stride = data.length / CORNERS;
        for (int i = 0; i < CORNERS; i++) {
            System.arraycopy(data, ((CORNERS - i) % CORNERS) * stride, reversed, i * stride, stride);
        }
        return new BakedQuad(reversed, quad.getTintIndex(), quad.getDirection().getOpposite(), quad.getSprite(), quad.isShade());
    }
    static void reverseLight(QuadLighting light, QuadLighting back) { back.reverseFrom(light); }
}
