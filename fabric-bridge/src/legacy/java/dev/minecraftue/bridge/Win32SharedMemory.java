package dev.minecraftue.bridge;

import com.sun.jna.Pointer;
import com.sun.jna.platform.win32.Kernel32;
import com.sun.jna.platform.win32.Win32Exception;
import com.sun.jna.platform.win32.WinBase;
import com.sun.jna.platform.win32.WinError;
import com.sun.jna.platform.win32.WinNT;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** JDK 17/21 mapping owner. Only the owning channel may publish, retire or unmap its view. */
final class Win32SharedMemory implements SharedMemory {
    private static final int FILE_MAP_WRITE = 0x0002;
    private final WinNT.HANDLE handle;
    private final Pointer view;
    private final ByteBuffer bytes;
    private boolean closed;

    private Win32SharedMemory(WinNT.HANDLE handle, Pointer view, int size) {
        this.handle = handle;
        this.view = view;
        bytes = view.getByteBuffer(0, size).order(ByteOrder.LITTLE_ENDIAN);
    }

    static Win32SharedMemory create(String name, long bytes) {
        int size = Math.toIntExact(bytes);
        if (size <= 0) throw new IllegalArgumentException("Invalid mapping size " + size);
        var kernel = Kernel32.INSTANCE;
        var handle = kernel.CreateFileMapping(WinBase.INVALID_HANDLE_VALUE, null, WinNT.PAGE_READWRITE, 0, size, name);
        int status = kernel.GetLastError();
        if (handle == null) throw new Win32Exception(status);
        Pointer ptr = null;
        try {
            if (status == WinError.ERROR_ALREADY_EXISTS) throw new IllegalStateException("Mapping already exists: " + name);
            ptr = kernel.MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, size);
            if (ptr == null) throw new Win32Exception(kernel.GetLastError());
            return new Win32SharedMemory(handle, ptr, size);
        } catch (RuntimeException | Error e) {
            if (ptr != null) kernel.UnmapViewOfFile(ptr);
            kernel.CloseHandle(handle);
            throw e;
        }
    }

    @Override public ByteBuffer buffer() {
        if (closed) throw new IllegalStateException("Mapping already closed");
        return bytes;
    }

    @Override
    public synchronized void close() {
        if (closed) return;
        closed = true;
        var kernel = Kernel32.INSTANCE;
        int status = kernel.UnmapViewOfFile(view) ? 0 : kernel.GetLastError();
        if (!kernel.CloseHandle(handle) && status == 0) status = kernel.GetLastError();
        if (status != 0) throw new Win32Exception(status);
    }
}
