package dev.minecraftue.bridge;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.lang.foreign.Arena;

final class AtlasMappings implements AutoCloseable {
    private final Arena arena = Arena.ofConfined();

    ByteBuffer map(FileChannel file, FileChannel.MapMode mode, long offset, long bytes) throws IOException {
        return file.map(mode, offset, bytes, arena).asByteBuffer();
    }

    public void close() { arena.close(); }
}
