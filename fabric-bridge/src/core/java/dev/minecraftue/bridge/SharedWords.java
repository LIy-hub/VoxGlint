package dev.minecraftue.bridge;

import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** The viewer reads aligned little-endian words. Odd sequence values mark an in-flight write. */
final class SharedWords {
    static final VarHandle INT = MethodHandles.byteBufferViewVarHandle(int[].class, ByteOrder.LITTLE_ENDIAN);
    static final VarHandle LONG = MethodHandles.byteBufferViewVarHandle(long[].class, ByteOrder.LITTLE_ENDIAN);

    private SharedWords() {}

    static long publish(ByteBuffer mapping, int sequenceAt, int dataAt, long sequence, ByteBuffer data, int bytes) {
        LONG.setOpaque(mapping, sequenceAt, sequence + 1);
        VarHandle.storeStoreFence();
        boolean littleEndian = data.order() == ByteOrder.LITTLE_ENDIAN;
        for (int offset = 0; offset < bytes; offset += Long.BYTES) {
            long word = data.getLong(offset);
            LONG.setOpaque(mapping, dataAt + offset, littleEndian ? word : Long.reverseBytes(word));
        }
        LONG.setRelease(mapping, sequenceAt, sequence + 2);
        return sequence + 2;
    }
}
