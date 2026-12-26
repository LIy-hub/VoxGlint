package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.QuadInstance;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.block.dispatch.BlockStateModel;
import net.minecraft.client.renderer.block.dispatch.BlockStateModelPart;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.Direction;
import net.minecraft.util.RandomSource;
import net.minecraft.world.level.block.state.BlockState;
import org.joml.Vector3fc;

import java.util.List;

final class McQuads {
    static final int CORNERS = BakedQuad.VERTEX_COUNT;
    private McQuads() {}

    static BakedQuad.MaterialInfo material(BakedQuad quad) { return quad.materialInfo(); }
    static Direction direction(BakedQuad quad) { return quad.direction(); }
    static long uv(BakedQuad quad, int vertex) { return quad.packedUV(vertex); }
    static Vector3fc position(BakedQuad quad, int vertex) { return quad.position(vertex); }
    static boolean animated(TextureAtlasSprite sprite) { return sprite.isAnimated(); }
    static ChunkSectionLayer layer(BakedQuad quad, BlockState state) { return quad.materialInfo().layer(); }
    static BlockStateModel model(BlockStateModelSet models, BlockState state) { return models.get(state); }
    static BlockStateModel missing(BlockStateModelSet models) { return models.missingModel(); }
    static TextureAtlasSprite particle(BlockStateModel model) {
        var material = model.particleMaterial();
        return material == null ? null : material.sprite();
    }
    static void collect(BlockStateModelSet models, BlockState state, RandomSource random, long seed, List<BlockStateModelPart> parts) {
        random.setSeed(seed);
        models.get(state).collectParts(random, parts);
    }
    static BakedQuad withUv(BakedQuad quad, long[] uv) {
        return new BakedQuad(quad.position0(), quad.position1(), quad.position2(), quad.position3(),
                uv[0], uv[1], uv[2], uv[3], quad.direction(), quad.materialInfo());
    }
    static BakedQuad reverse(BakedQuad quad) {
        return new BakedQuad(quad.position0(), quad.position3(), quad.position2(), quad.position1(),
                quad.packedUV0(), quad.packedUV3(), quad.packedUV2(), quad.packedUV1(),
                quad.direction().getOpposite(), quad.materialInfo());
    }
    static void reverseLight(QuadInstance instance, QuadInstance back) {
        for (int i = 0; i < CORNERS; i++) {
            int from = (CORNERS - i) % CORNERS;
            McLayers.copyTint(instance, from, back, i);
            back.setLightCoords(i, instance.getLightCoords(from));
        }
        back.setOverlayCoords(instance.overlayCoords());
    }
}
