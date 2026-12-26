package dev.minecraftue.bridge;

import net.minecraft.client.server.IntegratedServer;
import net.minecraft.server.MinecraftServer;
import net.minecraft.server.level.ChunkHolder;
import net.minecraft.server.level.ChunkMap;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.ChunkStatus;

import java.util.function.BiConsumer;

final class McGeneration {
    private McGeneration() {}

    static boolean paused(MinecraftServer server) { return server instanceof IntegratedServer local && local.paused; }
    static long[] tickTimes(MinecraftServer server) { return server.tickTimes; }
    static double averageTickMillis(MinecraftServer server) { return server.getAverageTickTime(); }
    static boolean generated(ChunkHolder holder) {
        var status = holder.getLastAvailableStatus();
        return status != null && status.isOrAfter(ChunkStatus.FEATURES);
    }

    static void schedule(MinecraftServer server, ChunkHolder holder, ChunkMap chunks,
                         BiConsumer<ChunkAccess, Throwable> completion) {
        holder.getOrScheduleFuture(ChunkStatus.FEATURES, chunks)
                .whenComplete((result, failure) -> server.execute(() ->
                        completion.accept(result == null ? null : result.left().orElse(null), failure)));
    }
}
