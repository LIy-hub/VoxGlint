package dev.minecraftue.bridge;

import io.netty.util.internal.PlatformDependent;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.util.ArrayList;
import java.util.List;

/** Release file views before closing DELETE_ON_CLOSE scratch files on Windows. */
final class AtlasMappings implements AutoCloseable {
    private final List<ByteBuffer> views = new ArrayList<>();

    ByteBuffer map(FileChannel file, FileChannel.MapMode mode, long offset, long bytes) throws IOException {
        var view = file.map(mode, offset, bytes);
        views.add(view);
        return view;
    }

    public void close() {
        for (ByteBuffer view : views) PlatformDependent.freeDirectBuffer(view);
        views.clear();
    }
}
