package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.BufferBuilder;
import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.VertexFormat;
import com.mojang.blaze3d.vertex.VertexSorting;
import dev.minecraftue.bridge.mixin.BufferBuilderAccessor;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.ItemBlockRenderTypes;
import net.minecraft.client.renderer.RenderType;
import net.minecraft.client.renderer.block.BlockRenderDispatcher;
import net.minecraft.client.renderer.block.ModelBlockRenderer;
import net.minecraft.client.renderer.chunk.RenderChunkRegion;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.util.RandomSource;
import net.minecraft.world.level.block.RenderShape;
import net.minecraft.world.phys.Vec3;

import java.nio.ByteBuffer;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * Vanilla 1.20.1 compiles inside RenderChunk.RebuildTask, which requires the live GL renderer.
 * Drive its model and liquid dispatchers directly on the captured region. Block entities are
 * handled by the bridge's dynamic pass and need no vanilla GPU upload or visibility graph.
 */
final class McSectionCompiler {
    private final BlockRenderDispatcher renderer;

    McSectionCompiler(Minecraft client) { renderer = client.getBlockRenderer(); }

    static final class Buffers implements AutoCloseable {
        private final Map<RenderType, BufferBuilder> builders = new LinkedHashMap<>();
        private boolean active;
        private boolean closed;

        private synchronized void acquire() {
            if (closed || active) throw new IllegalStateException("Section buffers unavailable");
            active = true;
        }

        private BufferBuilder select(RenderType layer, SectionCapture capture) {
            var builder = builders.computeIfAbsent(layer, type -> new BufferBuilder(Math.min(65536, type.bufferSize())));
            if (!builder.building()) builder.begin(VertexFormat.Mode.QUADS, DefaultVertexFormat.BLOCK);
            capture.selectLayer(layer, ((BufferBuilderAccessor) builder).minecraftUe$getVertexCount());
            return builder;
        }

        private void finish(Map<RenderType, SectionMesh> layers, VertexSorting sorting) {
            for (var entry : builders.entrySet()) {
                var builder = entry.getValue();
                if (!builder.building()) continue;
                if (entry.getKey() == RenderType.translucent() && !builder.isCurrentBatchEmpty()) {
                    builder.setQuadSorting(sorting);
                }
                var mesh = builder.endOrDiscardIfEmpty();
                if (mesh != null) layers.put(entry.getKey(), new SectionMesh(mesh));
            }
        }

        private synchronized void release(boolean complete) {
            active = false;
            // discard() alone leaves a partially built batch in the drawing state after an exception.
            if (!complete || closed) free();
        }

        private void free() {
            builders.values().forEach(SectionMesh::freeBuilder);
            builders.clear();
        }

        @Override public synchronized void close() {
            closed = true;
            // The stream uses a bounded wait on shutdown. A worker may still be finishing a mesh.
            if (!active) free();
        }
    }

    ByteBuffer encode(SectionPos section, RenderChunkRegion region, Vec3 eye, Buffers buffers,
                      SectionCapture capture, GlassFilterMaterials voxelFilters) {
        Map<RenderType, SectionMesh> layers = new LinkedHashMap<>();
        boolean complete = false;
        buffers.acquire();
        try {
            capture.useBakedModels(renderer.getBlockModelShaper());
            ModelBlockRenderer.enableCaching();
            try {
                render(section.origin(), region, buffers, capture);
            } finally {
                ModelBlockRenderer.clearCache();
            }
            buffers.finish(layers, VertexSorting.byDistance((float) (eye.x - section.minBlockX()),
                    (float) (eye.y - section.minBlockY()), (float) (eye.z - section.minBlockZ())));
            var volume = voxelFilters != null ? SectionVoxels.capture(section, region, voxelFilters, capture) : null;
            complete = true;
            return SectionMeshEncoder.encode(section, layers, capture, volume);
        } finally {
            try {
                for (var layer : layers.values()) layer.source().release();
            } finally {
                buffers.release(complete);
            }
        }
    }

    private void render(BlockPos origin, RenderChunkRegion region, Buffers buffers, SectionCapture capture) {
        var poses = new PoseStack();
        var modelView = capture.profiles.hasProxies() ? new FluidBlockProxy.ModelView(region, capture.profiles) : region;
        var random = RandomSource.create();
        for (var pos : BlockPos.betweenClosed(origin, origin.offset(15, 15, 15))) {
            var state = region.getBlockState(pos);
            if (state.isAir()) continue;
            capture.beginBlock(region, pos, state);
            var fluid = state.getFluidState();
            if (!fluid.isEmpty()) {
                capture.setFluid(fluid);
                try {
                    var out = buffers.select(ItemBlockRenderTypes.getRenderLayer(fluid), capture);
                    renderer.renderLiquid(pos, region, out, state, fluid);
                } finally {
                    capture.setFluid(null);
                }
            }
            // A real model or FluidState always owns its geometry. Only an explicit MI
            // block profile with an empty model can reach the static proxy path.
            boolean proxy = capture.profiles.hasProxies() && capture.profiles.proxy(state) != null;
            if (state.getRenderShape() != RenderShape.INVISIBLE) {
                var out = buffers.select(ItemBlockRenderTypes.getChunkRenderType(state), capture);
                int before = proxy ? ((BufferBuilderAccessor) out).minecraftUe$getVertexCount() : 0;
                poses.pushPose();
                poses.translate(pos.getX() & 15, pos.getY() & 15, pos.getZ() & 15);
                renderer.renderBatched(state, pos, proxy ? region : modelView, poses, out, true, random);
                poses.popPose();
                if (proxy && before != ((BufferBuilderAccessor) out).minecraftUe$getVertexCount()) continue;
            }
            if (proxy) {
                var source = capture.profiles.resolve(state);
                boolean water = capture.profiles.water(source);
                capture.setFluid(source);
                try {
                    var out = buffers.select(water ? RenderType.translucent() : RenderType.solid(), capture);
                    FluidBlockProxy.emit(region, pos, state, out, water, capture.profiles);
                } finally {
                    capture.setFluid(null);
                }
            }
        }
    }
}
