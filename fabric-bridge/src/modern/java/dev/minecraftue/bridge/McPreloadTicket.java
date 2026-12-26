package dev.minecraftue.bridge;

import dev.minecraftue.bridge.mixin.ServerChunkCacheAccessor;
import net.minecraft.server.level.ChunkHolder;
import net.minecraft.server.level.ChunkLevel;
import net.minecraft.server.level.ChunkMap;
import net.minecraft.server.level.ServerChunkCache;
import net.minecraft.server.level.TicketType;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.server.level.Ticket;

final class McPreloadTicket {
    private static final TicketType PRELOAD = new TicketType(200L,
            TicketType.FLAG_LOADING | TicketType.FLAG_CAN_EXPIRE_IF_UNLOADED);
    private final Ticket ticket = new Ticket(PRELOAD, ChunkLevel.byStatus(ChunkStatus.FEATURES));

    static boolean valid(ChunkPos pos) { return pos.isValid(); }
    static ChunkHolder holder(ChunkMap map, ChunkPos pos) { return map.getUpdatingChunkIfPresent(pos.pack()); }
    static void markUnsaved(ChunkAccess chunk) { chunk.markUnsaved(); }
    void add(ServerChunkCache cache, ChunkPos pos) {
        ((ServerChunkCacheAccessor) cache).minecraftUe$getTicketStorage().addTicket(ticket, pos);
    }
    void remove(ServerChunkCache cache, ChunkPos pos) {
        ((ServerChunkCacheAccessor) cache).minecraftUe$getTicketStorage().removeTicket(ticket, pos);
    }
}
