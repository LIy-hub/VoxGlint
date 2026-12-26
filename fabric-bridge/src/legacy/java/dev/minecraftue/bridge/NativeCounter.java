package dev.minecraftue.bridge;

import com.sun.jna.Native;
import com.sun.jna.ptr.LongByReference;
import com.sun.jna.win32.StdCallLibrary;

/** Use the same QPC epoch as the viewer. Loaded only if frame timing is negotiated. */
final class NativeCounter {
    private interface Kernel extends StdCallLibrary {
        Kernel INSTANCE = Native.load("kernel32", Kernel.class);
        boolean QueryPerformanceCounter(LongByReference result);
        boolean QueryPerformanceFrequency(LongByReference result);
    }

    private static final ThreadLocal<LongByReference> OUTPUT = ThreadLocal.withInitial(LongByReference::new);
    static final long FREQUENCY = frequency();

    private NativeCounter() {}

    private static long frequency() {
        LongByReference out = OUTPUT.get();
        if (!Kernel.INSTANCE.QueryPerformanceFrequency(out) || out.getValue() <= 0) {
            throw new IllegalStateException("QueryPerformanceFrequency failed");
        }
        return out.getValue();
    }

    static long now() {
        LongByReference out = OUTPUT.get();
        if (!Kernel.INSTANCE.QueryPerformanceCounter(out)) throw new IllegalStateException("QueryPerformanceCounter failed");
        return out.getValue();
    }
}
