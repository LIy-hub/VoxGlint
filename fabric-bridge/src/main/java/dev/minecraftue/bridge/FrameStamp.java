package dev.minecraftue.bridge;

import com.sun.jna.Library;
import com.sun.jna.Native;
import com.sun.jna.Platform;
import java.nio.ByteBuffer;

/** Optional v30 timing trailer in the same clock domain as UE FPlatformTime::Cycles64(). */
record FrameStamp(int request, long counter, long frequency) {
    static int bytes(FrameStamp stamp) {
        return stamp == null ? 0 : Integer.BYTES + 2 * Long.BYTES;
    }

    static FrameStamp capture(int request) {
        if (request == 0) return null;
        return new FrameStamp(request, counterNow(), frequencyHz());
    }

    static long counterNow() {
        if (Platform.isMac()) return MachClock.LIB.mach_absolute_time();
        return Platform.isWindows() ? NativeCounter.now() : System.nanoTime();
    }

    static long frequencyHz() {
        if (Platform.isMac()) return MachClock.FREQUENCY;
        return Platform.isWindows() ? NativeCounter.FREQUENCY : 1_000_000_000L;
    }

    private interface MachClock extends Library {
        MachClock LIB = Native.load("System", MachClock.class);
        long FREQUENCY = frequency();

        long mach_absolute_time();
        int mach_timebase_info(int[] timebase);

        private static long frequency() {
            // mach_timebase_info supplies nanoseconds per tick as numer/denom.
            int[] scale = new int[2];
            if (LIB.mach_timebase_info(scale) != 0 || scale[0] == 0 || scale[1] == 0) {
                throw new IllegalStateException("Invalid Mach timebase");
            }
            return Math.round(1.0e9 * Integer.toUnsignedLong(scale[1]) / Integer.toUnsignedLong(scale[0]));
        }
    }

    void write(ByteBuffer frame) {
        frame.putInt(request).putLong(counter).putLong(frequency);
    }
}
