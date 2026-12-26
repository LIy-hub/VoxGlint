package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;

public final class TerrainSharedMemoryContract {
    public static void main(String[] args) {
        ByteBuffer mesh = BridgeWire.frame(BridgeWire.SECTION_MESH, 44).position(49).flip();
        ByteBuffer lights = BridgeWire.frame(BridgeWire.SECTION_LIGHTS, 18).position(23).flip();
        int bulkStart = TerrainSharedMemory.HEADER_BYTES;
        int nearStart = bulkStart + TerrainSharedMemory.PAGE_BYTES * TerrainSharedMemory.BULK_PAGES;
        int largeStart = nearStart + TerrainSharedMemory.PAGE_BYTES * TerrainSharedMemory.PRIORITY_PAGES;
        int token = 0;
        try (var arena = new TerrainSharedMemory(123)) {
            List<ByteBuffer> descriptors = new ArrayList<>();
            for (int count = 0; count < 96; count++) {
                var descriptor = arena.publish(3, false, 0, mesh, lights);
                verify(descriptor, ++token, bulkStart + count * TerrainSharedMemory.PAGE_BYTES, 44, 18, false);
                descriptors.add(descriptor);
            }
            require(arena.publish(3, false, 0, mesh, lights) == null, "bulk lease count");
            for (int count = 0; count < 32; count++) {
                var descriptor = arena.publish(3, true, 0, mesh, lights);
                verify(descriptor, ++token, nearStart + count * TerrainSharedMemory.PAGE_BYTES, 44, 18, true);
            }
            require(arena.publish(3, true, 0, mesh, lights) == null, "priority lease count");

            int maxMeshBytes = BridgeWire.MAX_SECTION_FRAME_BYTES - 1;
            int maxLightBytes = BridgeWire.MAX_SECTION_LIGHTS_BYTES;
            var largeMesh = BridgeWire.frame(BridgeWire.SECTION_MESH, maxMeshBytes).position(5 + maxMeshBytes).flip();
            var largeLights = BridgeWire.frame(BridgeWire.SECTION_LIGHTS, maxLightBytes).position(5 + maxLightBytes).flip();
            var large = arena.publish(3, false, 0, largeMesh, largeLights);
            verify(large, ++token, largeStart, maxMeshBytes, maxLightBytes, false);
            require(token == TerrainSharedMemory.MAX_LEASES, "total lease count");
            require(arena.publish(3, true, 0, largeMesh, largeLights) == null, "large lane while held");

            require(arena.release(7) && !arena.release(7), "out-of-order and duplicate release");
            var reused = arena.publish(3, false, 0, mesh, lights);
            verify(reused, ++token, descriptors.get(6).getInt(17), 44, 18, false);
            require(arena.release(token - 1), "large lease release");
            long batch = 0x1234_5678_9ABC_DEF0L;
            verify(arena.publish(3, true, batch, largeMesh, largeLights),
                    ++token, largeStart, maxMeshBytes, maxLightBytes, true, batch);
            require(FrameStamp.capture(0) == null && FrameStamp.bytes(null) == 0, "disabled timing uses original layout");
            var first = FrameStamp.capture(77);
            var second = FrameStamp.capture(77);
            require(first.counter() > 0 && second.counter() >= first.counter() && first.frequency() > 0
                    && first.frequency() == second.frequency(), "monotonic UE clock with stable frequency");
            for (long edit : new long[]{0, batch}) {
                require(arena.release(token), "release before timed descriptor");
                var timed = arena.publish(3, true, edit, largeMesh, largeLights, first);
                int base = edit == 0 ? BridgeWire.TERRAIN_SHM_BYTES : BridgeWire.TERRAIN_SHM_BATCHED_BYTES;
                require(timed.getInt(0) == base + 21 && timed.getLong(9) == ++token && timed.limit() == base + 25,
                        "timed descriptor preserves token and exact framing");
                timed.position(5 + base);
                require(timed.getInt() == 77 && timed.getLong() == first.counter() && timed.getLong() == first.frequency()
                        && !timed.hasRemaining(), "timing trailer");
            }
            require(mesh.position() == 0 && lights.position() == 0, "caller retains input views");
        }
        System.out.printf("v27 terrain arena contract passed (max mesh %d bytes, max combined %d bytes, mapping %d bytes)%n",
                BridgeWire.MAX_SECTION_FRAME_BYTES - 1, TerrainSharedMemory.MAX_BODY_BYTES, TerrainSharedMemory.TOTAL_BYTES);
    }

    private static void verify(ByteBuffer descriptor, long token, int offset, int mesh, int lights, boolean urgent) {
        verify(descriptor, token, offset, mesh, lights, urgent, 0);
    }

    private static void verify(ByteBuffer descriptor, long token, int offset, int mesh, int lights, boolean urgent, long batch) {
        int bytes = 1 + (batch == 0 ? BridgeWire.TERRAIN_SHM_BYTES : BridgeWire.TERRAIN_SHM_BATCHED_BYTES);
        require(descriptor != null && descriptor.remaining() == Integer.BYTES + bytes, "descriptor length");
        ByteBuffer read = descriptor.duplicate();
        require(read.getInt() == bytes && read.get() == BridgeWire.TERRAIN_SHM && read.getInt() == 3, "descriptor header");
        require(read.getLong() == token && read.getInt() == offset, "descriptor lease");
        require(read.getInt() == mesh && read.getInt() == lights && read.get() == (urgent ? 1 : 0), "descriptor body");
        if (batch != 0) require(read.getLong() == batch, "descriptor batch");
        require(!read.hasRemaining(), "descriptor trailing bytes");
    }

    private static void require(boolean condition, String description) {
        if (!condition) {
            throw new AssertionError(description);
        }
    }
}
