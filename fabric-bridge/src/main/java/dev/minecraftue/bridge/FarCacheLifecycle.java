package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.server.MinecraftServer;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.LevelChunk;

import java.nio.ByteBuffer;
import java.nio.file.Path;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.function.BooleanSupplier;
import java.util.function.IntSupplier;

/**
 * Client-thread owner of the remote cache instance and its publication lifetime.
 * The existing RemoteChunkCache monitor protects the worker's notice state.
 * Integrated preloader and dirty-save hooks independently own their server state.
 *
 * Authority (streaming, current scene and window grant) is still computed by
 * the orchestrator at the original checkpoints, never by this owner.
 */
final class FarCacheLifecycle {
    private final RemoteChunkCache remote = new RemoteChunkCache();

    void pauseWrites() {
        IntegratedChunkPreloader.suspend();
        remote.pause();
    }

    void connectionChanging() {
        remote.unbind();
        pauseWrites();
    }

    void endSession() {
        remote.unbind();
        IntegratedChunkPreloader.suspend();
        remote.suspend();
    }

    void close() {
        IntegratedChunkPreloader.suspend();
        remote.close();
    }

    void notStreaming() {
        DirtyChunkSaves.select(null, 0);
        remote.unbind();
        IntegratedChunkPreloader.suspend();
    }

    void cacheFallback() {
        // The host revokes advertised save before it separately suspends preload.
        remote.unbind();
        remote.suspend();
    }

    void suspendPreload() { IntegratedChunkPreloader.suspend(); }
    void suspendCache() { remote.suspend(); }

    void tick(Minecraft minecraft, boolean useCache, boolean mayWrite) {
        remote.tick(minecraft, RemoteChunkCache.Access.forSession(useCache, mayWrite));
    }

    Path saveRoot(ClientLevel level) { return remote.saveRoot(level); }
    boolean needsWorldRefresh() { return remote.needsWorldRefresh(); }

    /**
     * World submission must be ordered against completed remote writes and
     * cache binding on the *same* monitor the worker uses. The rejection path
     * must mark pending before invalidating dirty tracking and unbinding;
     * successful scene publication is recorded by the host after this returns.
     */
    boolean enqueueWorld(LocalTransport.Connection connection, ScenePublication facts,
                         ByteBuffer world, boolean dirtyChunks, Path remoteSave) {
        return enqueueWorldLocked(remote, () -> {
            ByteBuffer worldFrame = world.flip();
            return connection.controlShm.supports(ControlSharedMemory.CAP_API_LIGHTS)
                    ? connection.sendTerrain(List.of(worldFrame, BridgeWire.apiLights(facts.allocated(), List.of())))
                    : connection.sendTerrain(worldFrame);
        }, facts::rejectedWorld, () -> DirtyChunkSaves.select(null, 0), remote::unbind,
                () -> remote.bind(dirtyChunks && remoteSave != null));
    }

    // Package-private seam: execute the production transaction with deterministic
    // collaborators in the atlas contract. No callbacks outlive this invocation.
    static boolean enqueueWorldLocked(Object monitor, BooleanSupplier enqueue, Runnable markRejected,
                                      Runnable clearDirty, Runnable unbind, Runnable bind) {
        synchronized (monitor) {
            if (!enqueue.getAsBoolean()) {
                markRejected.run();
                clearDirty.run();
                unbind.run();
                return false;
            }
            bind.run();
            return true;
        }
    }

    void selectDirty(ServerLevel level, int scene) { DirtyChunkSaves.select(level, scene); }
    void clearDirty() { DirtyChunkSaves.select(null, 0); }

    void requestPreload(Minecraft minecraft, ClientLevel level, IntSupplier near) {
        var server = minecraft.getSingleplayerServer();
        IntegratedChunkPreloader.updateRequest(minecraft, server == null ? null : server.getLevel(level.dimension()), near.getAsInt());
    }

    void publish(LocalTransport.Connection connection, int scene) {
        DirtyChunkSaves.publish(connection, scene);
        remote.publish(connection, scene);
    }

    void changed(ClientLevel level, ChunkPos pos) { remote.changed(level, pos); }
    void changed(LevelChunk chunk) { remote.changed(chunk); }
    void dropped(ClientLevel level, ChunkPos pos) { remote.dropped(level, pos); }
    CompletableFuture<Long> clearCurrentCache() { return remote.clearCurrentCache(); }
    RemoteChunkCache.Stats remoteStats() { return remote.stats(); }
    IntegratedChunkPreloader.Stats preloadStats(MinecraftServer server) { return IntegratedChunkPreloader.stats(server); }
}
