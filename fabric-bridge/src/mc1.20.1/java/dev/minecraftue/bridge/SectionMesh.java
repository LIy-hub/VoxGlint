package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.BufferBuilder;
import org.lwjgl.system.MemoryUtil;

import java.nio.ByteBuffer;

/** Non-owning view. 1.20.1 supplies an empty index slice even for an unindexed draw. */
record SectionMesh(BufferBuilder.RenderedBuffer source) {
    BufferBuilder.DrawState drawState() { return source.drawState(); }
    ByteBuffer vertexBuffer() { return source.vertexBuffer(); }
    ByteBuffer indexBuffer() { return drawState().sequentialIndex() ? null : source.indexBuffer(); }

    // MemoryTracker.create/resize use getAllocator(false). Free only our own builders,
    // using the post-resize address, after the last RenderedBuffer is released.
    static void freeBuilder(BufferBuilder builder) {
        MemoryUtil.getAllocator(false).free(MemoryUtil.memAddress0(builder.buffer));
    }
}
