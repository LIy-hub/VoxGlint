package dev.minecraftue.bridge;

import com.sun.jna.Library;
import com.sun.jna.Native;
import com.sun.jna.Pointer;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.UUID;

final class MacSharedMemory implements SharedMemory {
    private interface LibC extends Library {
        int shm_open(String name, int flags, Object... mode);
        int shm_unlink(String name);
        int ftruncate(int fd, long bytes);
        Pointer mmap(Pointer address, long bytes, int protections, int flags, int fd, long offset);
        int munmap(Pointer address, long bytes);
        int close(int fd);
        int getpagesize();
    }

    private static final LibC LIB = Native.load("System", LibC.class);
    private static final int O_RDWR = 2, O_CREAT = 0x200, O_EXCL = 0x800;
    private static final int PROT_READ_WRITE = 3, MAP_SHARED = 1;
    private final String name;
    private final Pointer address;
    private final long size;
    private final ByteBuffer view;
    private boolean closed;

    private MacSharedMemory(String name, Pointer address, long size, long bytes) {
        this.name = name;
        this.address = address;
        this.size = size;
        // mmap is page aligned. Expose only the protocol payload to Java.
        view = address.getByteBuffer(0, bytes).order(ByteOrder.LITTLE_ENDIAN);
    }

    static MacSharedMemory create(UUID id, long bytes) {
        // Darwin limits shm names to 31 bytes. UE adds the leading slash on its side.
        String name = "/vg" + id.toString().replace("-", "").substring(0, 28);
        long page = LIB.getpagesize();
        long size = ((bytes + page - 1) / page) * page;
        int fd = LIB.shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd < 0) throw failure("shm_open");
        try {
            if (LIB.ftruncate(fd, size) != 0) throw failure("ftruncate");
            Pointer address = LIB.mmap(null, size, PROT_READ_WRITE, MAP_SHARED, fd, 0);
            if (Pointer.nativeValue(address) == -1L) throw failure("mmap");
            try {
                return new MacSharedMemory(name, address, size, bytes);
            } catch (RuntimeException | Error e) {
                LIB.munmap(address, size);
                throw e;
            }
        } catch (RuntimeException | Error e) {
            LIB.shm_unlink(name);
            throw e;
        } finally {
            LIB.close(fd);
        }
    }

    private static IllegalStateException failure(String operation) {
        return new IllegalStateException(operation + " failed with errno " + Native.getLastError());
    }

    @Override public ByteBuffer buffer() {
        if (closed) throw new IllegalStateException("Mapping already closed");
        return view;
    }

    @Override public synchronized void close() {
        if (closed) return;
        closed = true;
        LIB.shm_unlink(name);
        if (LIB.munmap(address, size) != 0) throw failure("munmap");
    }
}
