package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.MeshData;
import com.mojang.blaze3d.vertex.QuadInstance;
import net.minecraft.client.renderer.block.BlockAndTintGetter;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;

final class McLayers {
    private McLayers() {}
    static final int COUNT = ChunkSectionLayer.values().length;
    static int index(ChunkSectionLayer layer) { return layer.ordinal(); }
    static boolean translucent(ChunkSectionLayer layer) { return layer == ChunkSectionLayer.TRANSLUCENT; }
    static boolean cutout(ChunkSectionLayer layer) { return layer == ChunkSectionLayer.CUTOUT; }
    static boolean quads(MeshData.DrawState state) { return state.primitiveTopology() == PrimitiveTopology.QUADS; }
    static boolean shortIndices(MeshData.DrawState state) { return state.indexType() == IndexType.SHORT; }
    static float upShade(BlockAndTintGetter level) { return level.cardinalLighting().up(); }
    static void copyTint(QuadInstance src, int from, QuadInstance dst, int to) {
        dst.setColor(src.getColor());
        dst.setBrightness(to, src.getBrightness(from));
    }
}
