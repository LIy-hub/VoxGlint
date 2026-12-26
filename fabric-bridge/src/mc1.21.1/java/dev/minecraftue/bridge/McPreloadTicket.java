package dev.minecraftue.bridge;

import dev.minecraftue.bridge.mixin.ServerChunkCacheAccessor;
import dev.minecraftue.bridge.mixin.UpdatingChunkAccessor;
import net.minecraft.server.level.ChunkHolder;
import net.minecraft.server.level.ChunkLevel;
import net.minecraft.server.level.ChunkMap;
import net.minecraft.server.level.ServerChunkCache;
import net.minecraft.server.level.TicketType;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.status.ChunkStatus;

import java.util.Comparator;

final class McPreloadTicket {
    private static final TicketType<ChunkPos> PRELOAD = TicketType.create("voxglint_preload",
            Comparator.comparingLong(ChunkPos::toLong), 200);
    private static final int LEVEL = ChunkLevel.byStatus(ChunkStatus.FEATURES);

    static boolean valid(ChunkPos pos) {
        return Math.abs((long) pos.x) < (net.minecraft.world.level.Level.MAX_LEVEL_SIZE >> 4)
                && Math.abs((long) pos.z) < (net.minecraft.world.level.Level.MAX_LEVEL_SIZE >> 4);
    }
    static ChunkHolder holder(ChunkMap map, ChunkPos pos) {
        return ((UpdatingChunkAccessor) map).minecraftUe$holder(pos.toLong());
    }
    static void markUnsaved(ChunkAccess chunk) { chunk.setUnsaved(true); }
    void add(ServerChunkCache cache, ChunkPos pos) {
        ((ServerChunkCacheAccessor) cache).minecraftUe$distance().addTicket(PRELOAD, pos, LEVEL, pos);
    }
    void remove(ServerChunkCache cache, ChunkPos pos) {
        ((ServerChunkCacheAccessor) cache).minecraftUe$distance().removeTicket(PRELOAD, pos, LEVEL, pos);
    }
}
