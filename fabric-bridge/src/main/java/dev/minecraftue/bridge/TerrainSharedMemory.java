package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.util.BitSet;
import java.util.HashMap;
import java.util.Map;
import java.util.UUID;

/** One writer and one reader per connection. TCP publication and return transfer ownership of each range. */
final class TerrainSharedMemory implements AutoCloseable {
    static final int HEADER_BYTES = 64;
    static final int PAGE_BYTES = 16 * 1024;
    static final int BULK_PAGES = 1024;
    static final int PRIORITY_PAGES = 256;
    static final int MAX_BODY_BYTES = BridgeWire.MAX_SECTION_FRAME_BYTES - 1 + BridgeWire.MAX_SECTION_LIGHTS_BYTES;
    static final int LARGE_PAGES = (MAX_BODY_BYTES + PAGE_BYTES - 1) / PAGE_BYTES;
    static final int TOTAL_BYTES = HEADER_BYTES + (BULK_PAGES + PRIORITY_PAGES + LARGE_PAGES) * PAGE_BYTES;
    static final int MAX_LEASES = 96 + 32 + 1;
    private static final int FRAME_HEADER_BYTES = Integer.BYTES + 1;

    private final UUID id = UUID.randomUUID();
    private final SharedMemory memory;
    private final ByteBuffer segment;
    private final Lane bulk = new Lane(0, BULK_PAGES, 96);
    private final Lane priority = new Lane(BULK_PAGES, PRIORITY_PAGES, 32);
    private final Lane large = new Lane(BULK_PAGES + PRIORITY_PAGES, LARGE_PAGES, 1);
    private final Map<Long, Lease> leases = new HashMap<>();
    private long nextToken;
    private boolean closed;

    TerrainSharedMemory(long nonce) {
        memory = SharedMemory.create(id, TOTAL_BYTES);
        segment = memory.buffer();
        segment.putInt(0, BridgeWire.MAGIC);
        segment.putInt(4, BridgeWire.VERSION);
        segment.putInt(8, TOTAL_BYTES);
        segment.putInt(12, HEADER_BYTES);
        segment.putLong(16, nonce);
    }

    UUID id() {
        return id;
    }

    ByteBuffer publish(int scene, boolean urgent, long batch, ByteBuffer mesh, ByteBuffer lights) {
        return publish(scene, urgent, batch, mesh, lights, null);
    }

    synchronized ByteBuffer publish(int scene, boolean urgent, long batch, ByteBuffer mesh, ByteBuffer lights, FrameStamp stamp) {
        if (closed) {
            return null;
        }
        int meshBytes = mesh.remaining() - FRAME_HEADER_BYTES;
        int lightBytes = lights.remaining() - FRAME_HEADER_BYTES;
        if (meshBytes < BridgeWire.SECTION_HEADER_BYTES + BridgeWire.SECTION_WATER_HEADER_BYTES
                || meshBytes >= BridgeWire.MAX_SECTION_FRAME_BYTES
                || lightBytes < BridgeWire.SECTION_LIGHTS_HEADER_BYTES || lightBytes > BridgeWire.MAX_MATERIAL_LIGHTS_BYTES
                || meshBytes + lightBytes > MAX_BODY_BYTES) {
            throw new IllegalArgumentException("Invalid terrain shared memory payload size");
        }
        int pages = (meshBytes + lightBytes + PAGE_BYTES - 1) / PAGE_BYTES;
        Lease lease = urgent ? priority.claim(pages) : null;
        if (lease == null) {
            lease = (pages <= BULK_PAGES ? bulk : large).claim(pages);
        }
        if (lease == null) {
            return null;
        }
        int offset = HEADER_BYTES + (lease.lane.firstPage + lease.page) * PAGE_BYTES;
        try {
            segment.put(offset, mesh, mesh.position() + FRAME_HEADER_BYTES, meshBytes);
            segment.put(offset + meshBytes, lights, lights.position() + FRAME_HEADER_BYTES, lightBytes);
        } catch (RuntimeException failure) {
            lease.lane.release(lease);
            throw failure;
        }
        long token = ++nextToken;
        leases.put(token, lease);
        int descriptorBytes = batch == 0 ? BridgeWire.TERRAIN_SHM_BYTES : BridgeWire.TERRAIN_SHM_BATCHED_BYTES;
        ByteBuffer descriptor = BridgeWire.frame(BridgeWire.TERRAIN_SHM, descriptorBytes + FrameStamp.bytes(stamp))
                .putInt(scene).putLong(token).putInt(offset).putInt(meshBytes).putInt(lightBytes)
                .put((byte) (urgent ? 1 : 0));
        if (batch != 0) descriptor.putLong(batch);
        if (stamp != null) stamp.write(descriptor);
        return descriptor.flip();
    }

    synchronized boolean release(long token) {
        Lease lease = leases.remove(token);
        if (lease == null) {
            return false;
        }
        lease.lane.release(lease);
        return true;
    }

    @Override
    public synchronized void close() {
        if (!closed) {
            closed = true;
            leases.clear();
            memory.close();
        }
    }

    private static final class Lane {
        private final int firstPage;
        private final int pages;
        private final int maxLeases;
        private final BitSet occupied;
        private int inFlight;

        private Lane(int firstPage, int pages, int maxLeases) {
            this.firstPage = firstPage;
            this.pages = pages;
            this.maxLeases = maxLeases;
            occupied = new BitSet(pages);
        }

        private Lease claim(int count) {
            if (inFlight == maxLeases || count > pages) {
                return null;
            }
            for (int page = occupied.nextClearBit(0); page + count <= pages;) {
                int next = occupied.nextSetBit(page);
                if (next < 0 || next >= page + count) {
                    occupied.set(page, page + count);
                    inFlight++;
                    return new Lease(this, page, count);
                }
                page = occupied.nextClearBit(next);
            }
            return null;
        }

        private void release(Lease lease) {
            occupied.clear(lease.page, lease.page + lease.pages);
            inFlight--;
        }
    }

    private record Lease(Lane lane, int page, int pages) {}
}
