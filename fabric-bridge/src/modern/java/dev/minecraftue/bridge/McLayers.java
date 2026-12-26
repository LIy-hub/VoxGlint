package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.MeshData;
import com.mojang.blaze3d.vertex.QuadInstance;
import net.minecraft.client.renderer.block.BlockAndTintGetter;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import com.mojang.blaze3d.IndexType;
import com.mojang.blaze3d.PrimitiveTopology;

import static com.mojang.blaze3d.vertex.DefaultVertexFormat.*;

final class McLayers {
    private McLayers() {}
    static final int COUNT = ChunkSectionLayer.values().length;
    static int index(ChunkSectionLayer layer) { return layer.ordinal(); }
    static boolean translucent(ChunkSectionLayer layer) { return layer == ChunkSectionLayer.TRANSLUCENT; }
    static boolean cutout(ChunkSectionLayer layer) { return layer == ChunkSectionLayer.CUTOUT; }
    static boolean quads(MeshData.DrawState state) { return state.primitiveTopology() == PrimitiveTopology.QUADS; }
    static boolean shortIndices(MeshData.DrawState state) { return state.indexType() == IndexType.SHORT; }
    static float upShade(BlockAndTintGetter level) { return level.cardinalLighting().up(); }
    static int position(MeshData.DrawState s) { return s.format().getElement(POSITION_SEMANTIC_NAME).offset(); }
    static int uv(MeshData.DrawState s) { return s.format().getElement(UV0_SEMANTIC_NAME).offset(); }
    static int light(MeshData.DrawState s) { return s.format().getElement(UV2_SEMANTIC_NAME).offset(); }
    static int color(MeshData.DrawState s) { return s.format().getElement(COLOR_SEMANTIC_NAME).offset(); }
    static void copyTint(QuadInstance src, int from, QuadInstance dst, int to) {
        dst.setColor(to, src.getColor(from));
    }
}
