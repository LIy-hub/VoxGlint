package dev.minecraftue.bridge;

import com.sun.jna.Platform;
import java.nio.ByteBuffer;
import java.util.Locale;
import java.util.UUID;

interface SharedMemory extends AutoCloseable {
    static SharedMemory create(UUID id, long bytes) {
        if (Platform.isMac()) {
            return MacSharedMemory.create(id, bytes);
        }
        return Win32SharedMemory.create("{" + id.toString().toUpperCase(Locale.ROOT) + "}", bytes);
    }

    ByteBuffer buffer();
    @Override void close();
}
