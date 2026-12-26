package dev.minecraftue.bridge;

import net.minecraft.server.MinecraftServer;
import net.minecraft.server.level.ChunkHolder;
import net.minecraft.server.level.ChunkMap;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.status.ChunkStatus;

import java.util.function.BiConsumer;

/** Version-dependent server timing and chunk generation. Admission and retry policy live in the preloader. */
final class McGeneration {
    private McGeneration() {}

    static boolean paused(MinecraftServer server) { return server.isPaused(); }
    static long[] tickTimes(MinecraftServer server) { return server.getTickTimesNanos(); }
    static double averageTickMillis(MinecraftServer server) { return server.getAverageTickTimeNanos() / 1_000_000.0; }
    static boolean generated(ChunkHolder holder) { return holder.getChunkIfPresent(ChunkStatus.FEATURES) != null; }

    static void schedule(MinecraftServer server, ChunkHolder holder, ChunkMap chunks,
                         BiConsumer<ChunkAccess, Throwable> completion) {
        holder.scheduleChunkGenerationTask(ChunkStatus.FEATURES, chunks)
                .whenComplete((result, failure) -> server.execute(() ->
                        completion.accept(result == null ? null : result.orElse(null), failure)));
    }
}
