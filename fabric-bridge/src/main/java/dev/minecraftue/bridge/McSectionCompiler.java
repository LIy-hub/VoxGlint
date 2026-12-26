package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.VertexSorting;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.SectionBufferBuilderPack;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.core.SectionPos;
import net.minecraft.world.phys.Vec3;

import java.nio.ByteBuffer;

/** Own the vanilla compilation API and keep native mesh lifetimes inside the compiler worker. */
final class McSectionCompiler {
    private final SectionCompiler compiler;

    McSectionCompiler(Minecraft client) {
        compiler = McTerrain.compiler(client);
    }

    static final class Buffers implements AutoCloseable {
        private final SectionBufferBuilderPack pack = new SectionBufferBuilderPack();

        @Override public void close() { pack.close(); }
    }

    ByteBuffer encode(SectionPos section, RenderSectionRegion region, Vec3 eye, Buffers buffers,
                      SectionCapture capture, GlassFilterMaterials voxelFilters) {
        var sort = VertexSorting.byDistance((float) (eye.x - section.minBlockX()),
                (float) (eye.y - section.minBlockY()), (float) (eye.z - section.minBlockZ()));
        SectionCompiler.Results result = null;
        try {
            result = compiler.compile(section, region, sort, buffers.pack);
            // The encoder copies every attribute into the wire frame. No MeshData outlives the worker buffers.
            // Collect sparse model emission only after vanilla compilation completed.
            var volume = voxelFilters != null ? SectionVoxels.capture(section, region, voxelFilters, capture) : null;
            return SectionMeshEncoder.encode(section, result.renderedLayers, capture, volume);
        } finally {
            if (result == null) {
                buffers.pack.discardAll();
            } else {
                try {
                    result.release();
                } finally {
                    buffers.pack.clearAll();
                }
            }
        }
    }
}
