package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.MeshData;
import com.mojang.blaze3d.vertex.VertexFormat;
import com.mojang.blaze3d.vertex.VertexFormatElement;
import net.minecraft.client.renderer.block.BlockAndTintGetter;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;

final class McLayers {
    private McLayers() {}
    static final int COUNT = ChunkSectionLayer.chunkBufferLayers().size();
    static int index(ChunkSectionLayer layer) { return ChunkSectionLayer.chunkBufferLayers().indexOf(layer); }
    static boolean translucent(ChunkSectionLayer layer) { return layer == ChunkSectionLayer.translucent() || layer == ChunkSectionLayer.tripwire(); }
    static boolean cutout(ChunkSectionLayer layer) { return layer == ChunkSectionLayer.cutout() || layer == ChunkSectionLayer.cutoutMipped(); }
    static boolean quads(MeshData.DrawState state) { return state.mode() == VertexFormat.Mode.QUADS; }
    static boolean shortIndices(MeshData.DrawState state) { return state.indexType() == VertexFormat.IndexType.SHORT; }
    static float upShade(BlockAndTintGetter level) { return level.getShade(net.minecraft.core.Direction.UP, true); }
    static int position(MeshData.DrawState s) { return s.format().getOffset(VertexFormatElement.POSITION); }
    static int uv(MeshData.DrawState s) { return s.format().getOffset(VertexFormatElement.UV0); }
    static int light(MeshData.DrawState s) { return s.format().getOffset(VertexFormatElement.UV2); }
    static int color(MeshData.DrawState s) { return s.format().getOffset(VertexFormatElement.COLOR); }
}
