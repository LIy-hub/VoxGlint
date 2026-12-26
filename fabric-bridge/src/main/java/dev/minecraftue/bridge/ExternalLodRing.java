package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Locale;
import java.util.UUID;

/** One producer for the lifetime of the mapping. The viewer owns consumed and status. */
final class ExternalLodRing implements AutoCloseable {
    static final int MAGIC = 0x444F4C56;
    static final int VERSION = 1;
    static final int HEADER_BYTES = 256;
    static final int SLOT_BYTES = 1_114_112;
    static final int SLOT_COUNT = 16;
    static final int TOTAL_BYTES = HEADER_BYTES + SLOT_BYTES * SLOT_COUNT;
    static final int PUBLISHED = 64;
    static final int CONSUMED = 128;
    static final int VIEWER_STATUS = 136;
    static final long MAPPED = 1L;
    static final long VOXY_APPLIED = 1L << 1;
    static final long DH_APPLIED = 1L << 2;
    static final long MEMORY_PRESSURE = 1L << 3;
    static final long STREAM_ERROR = 1L << 31;


    private final UUID id;
    private final Win32SharedMemory memory;
    private final ByteBuffer segment;
    private final ByteBuffer[] slots = new ByteBuffer[SLOT_COUNT];
    private long published;
    private long bytes;
    private long fullPolls;

    ExternalLodRing(long nonce) {
        this(UUID.randomUUID(), nonce);
    }

    private ExternalLodRing(UUID id, long nonce) {
        this(id, Win32SharedMemory.create("{" + id.toString().toUpperCase(Locale.ROOT) + "}", TOTAL_BYTES), nonce);
    }

    private ExternalLodRing(UUID id, Win32SharedMemory memory, long nonce) {
        this(id, memory, memory.buffer(), nonce);
    }

    ExternalLodRing(ByteBuffer segment, long nonce) {
        this(null, null, segment, nonce);
    }

    private ExternalLodRing(UUID id, Win32SharedMemory memory, ByteBuffer segment, long nonce) {
        this.id = id;
        this.memory = memory;
        this.segment = segment.order(ByteOrder.LITTLE_ENDIAN);
        if (segment.capacity() != TOTAL_BYTES) {
            throw new IllegalArgumentException("Invalid external LOD mapping size");
        }
        for (int i = 0; i < HEADER_BYTES; i += Long.BYTES) segment.putLong(i, 0L);
        segment.putInt(0, MAGIC);
        segment.putInt(4, VERSION);
        segment.putLong(8, nonce);
        segment.putInt(16, HEADER_BYTES);
        segment.putInt(20, SLOT_BYTES);
        segment.putInt(24, SLOT_COUNT);
        for (int i = 0; i < SLOT_COUNT; i++) {
            slots[i] = segment.slice(Math.toIntExact(slotOffset(i)), SLOT_BYTES).order(ByteOrder.LITTLE_ENDIAN);
        }
    }

    static long slotOffset(long counter) {
        return HEADER_BYTES + (counter & (SLOT_COUNT - 1)) * SLOT_BYTES;
    }

    ByteBuffer registration() {
        return BridgeWire.frame(BridgeWire.EXTERNAL_LOD_SHM, BridgeWire.EXTERNAL_LOD_SHM_BYTES)
                .putLong(id.getMostSignificantBits()).putLong(id.getLeastSignificantBits())
                .putLong(TOTAL_BYTES).flip();
    }

    long consumed() {
        return (long) SharedWords.LONG.getAcquire(segment, CONSUMED);
    }

    long viewerStatus() {
        return (long) SharedWords.LONG.getAcquire(segment, VIEWER_STATUS);
    }

    ByteBuffer claim() {
        long occupancy = published - consumed();
        if (occupancy < 0 || occupancy > SLOT_COUNT) {
            throw new IllegalStateException("Invalid external LOD consumer counter");
        }
        if (occupancy == SLOT_COUNT) {
            fullPolls++;
            return null;
        }
        return slots[(int) (published & (SLOT_COUNT - 1))].clear();
    }

    void commit(ByteBuffer slot) {
        int length = slot.position();
        if (slot != slots[(int) (published & (SLOT_COUNT - 1))]
                || length < ExternalLodEncoder.RECORD_BYTES || length > SLOT_BYTES || slot.getInt(0) != length) {
            throw new IllegalArgumentException("Invalid external LOD publication");
        }
        bytes += length;
        SharedWords.LONG.setRelease(segment, PUBLISHED, ++published);
    }

    long published() { return published; }
    long bytes() { return bytes; }
    long fullPolls() { return fullPolls; }

    @Override
    public void close() {
        if (memory != null) memory.close();
    }
}
