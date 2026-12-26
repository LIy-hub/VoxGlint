package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ClientChunkCache;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkStatus;
import net.minecraft.world.level.chunk.LevelChunk;

final class McChunks {
    private McChunks() {}

    static LevelChunk loaded(ClientChunkCache chunks, int x, int z) {
        return chunks.getChunk(x, z, ChunkStatus.FULL, false);
    }

    static LevelChunk loaded(ClientChunkCache chunks, ChunkPos pos) {
        return loaded(chunks, pos.x, pos.z);
    }

    static boolean inView(int centerX, int centerZ, int radius, int x, int z) {
        // Match UE InNearFootprint. ChunkMap.isChunkInRange includes a packet prefetch row
        // on the dominant axis, which would overlap the renderer's first distant column.
        long dx = Math.max(0, Math.abs((long) x - centerX) - 1);
        long dz = Math.max(0, Math.abs((long) z - centerZ) - 1);
        return dx * dx + dz * dz < (long) radius * radius;
    }
}
