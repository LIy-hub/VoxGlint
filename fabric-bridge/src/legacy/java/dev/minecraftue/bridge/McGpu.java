package dev.minecraftue.bridge;

import com.mojang.blaze3d.pipeline.RenderTarget;

import java.nio.ByteBuffer;
import java.util.Optional;
import java.util.function.Consumer;

import static org.lwjgl.opengl.GL32C.*;

/** The 1.20/1.21 renderer owns an immediate GL context. All calls run on its render thread. */
final class McGpu {
    private McGpu() {}

    static String backend() { return "OpenGL"; }
    static int texture(RenderTarget target) { return target.getColorTextureId(); }
    static Optional<HudInterop> vulkanInterop(RenderTarget target) { return Optional.empty(); }
    static Fence fence() {
        long sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (sync == 0) throw new IllegalStateException("Cannot create GL completion fence");
        glFlush();
        return new Fence(sync);
    }

    record Fence(long sync) implements AutoCloseable {
        boolean ready() {
            int status = glClientWaitSync(sync, 0, 0);
            if (status == GL_WAIT_FAILED) throw new IllegalStateException("GL fence wait failed");
            return status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED;
        }
        public void close() { glDeleteSync(sync); }
    }

    static final class Readback implements HudReadback {
        private int buffer;
        private int bytes;
        private Fence fence;
        private Consumer<ByteBuffer> consume;

        public void request(RenderTarget target, Consumer<ByteBuffer> consume) {
            if (fence != null) throw new IllegalStateException("Readback slot still in use");
            int oldBuffer = glGetInteger(GL_PIXEL_PACK_BUFFER_BINDING);
            int oldTexture = glGetInteger(GL_TEXTURE_BINDING_2D);
            int alignment = glGetInteger(GL_PACK_ALIGNMENT);
            int rowLength = glGetInteger(GL_PACK_ROW_LENGTH);
            int skipRows = glGetInteger(GL_PACK_SKIP_ROWS);
            int skipPixels = glGetInteger(GL_PACK_SKIP_PIXELS);
            try {
                if (buffer == 0) buffer = glGenBuffers();
                glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
                int size = target.width * target.height * 4;
                if (bytes != size) {
                    glBufferData(GL_PIXEL_PACK_BUFFER, size, GL_STREAM_READ);
                    bytes = size;
                }
                glPixelStorei(GL_PACK_ALIGNMENT, 4);
                glPixelStorei(GL_PACK_ROW_LENGTH, 0);
                glPixelStorei(GL_PACK_SKIP_ROWS, 0);
                glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
                glBindTexture(GL_TEXTURE_2D, texture(target));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0L);
                fence = fence();
                this.consume = consume;
            } finally {
                glBindTexture(GL_TEXTURE_2D, oldTexture);
                glPixelStorei(GL_PACK_ALIGNMENT, alignment);
                glPixelStorei(GL_PACK_ROW_LENGTH, rowLength);
                glPixelStorei(GL_PACK_SKIP_ROWS, skipRows);
                glPixelStorei(GL_PACK_SKIP_PIXELS, skipPixels);
                glBindBuffer(GL_PIXEL_PACK_BUFFER, oldBuffer);
            }
        }

        public boolean pollPending() {
            if (fence == null) return false;
            if (!fence.ready()) return true;
            int oldBuffer = glGetInteger(GL_PIXEL_PACK_BUFFER_BINDING);
            try {
                glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
                ByteBuffer pixels = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, bytes, GL_MAP_READ_BIT);
                if (pixels == null) throw new IllegalStateException("Cannot map HUD pixel buffer");
                try {
                    consume.accept(pixels);
                } finally {
                    glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
                }
            } finally {
                glBindBuffer(GL_PIXEL_PACK_BUFFER, oldBuffer);
                fence.close();
                fence = null;
                consume = null;
            }
            return false;
        }

        public void release() {
            // OpenGL defers deleting storage still referenced by enqueued commands.
            if (fence != null) fence.close();
            fence = null;
            consume = null;
            if (buffer != 0) glDeleteBuffers(buffer);
            buffer = bytes = 0;
        }
    }
}
