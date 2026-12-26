package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ClientChunkCache;
import net.minecraft.server.level.ChunkTrackingView;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.status.ChunkStatus;

/** Client-side lookups must never request generation or substitute an empty chunk. */
final class McChunks {
    private McChunks() {}

    static LevelChunk loaded(ClientChunkCache chunks, int x, int z) {
        return chunks.getChunk(x, z, ChunkStatus.FULL, false);
    }

    static LevelChunk loaded(ClientChunkCache chunks, ChunkPos pos) {
        return loaded(chunks, McWorld.x(pos), McWorld.z(pos));
    }

    static boolean inView(int centerX, int centerZ, int radius, int x, int z) {
        return ChunkTrackingView.isInViewDistance(centerX, centerZ, radius, x, z);
    }
}
