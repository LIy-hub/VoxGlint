package dev.minecraftue.bridge;

import java.nio.file.Path;
import java.util.Objects;

/**
 * Client-thread scene publication facts. Allocation is not successful reliable
 * queue acceptance, and queue acceptance is not the renderer's ready receipt.
 * This owner does not send packets, bind caches, read the window or authorize
 * anything on its own. The orchestrator keeps those ordered side effects.
 */
final class ScenePublication {
    private int allocated;
    private int published;
    private boolean pending;
    private boolean terrainFailed;
    private Path advertisedSave;
    private boolean preload;

    int allocated() { return allocated; }
    int published() { return published; }
    boolean pending() { return pending; }
    boolean terrainFailed() { return terrainFailed; }
    boolean preload() { return preload; }

    /** Preserve the existing int wire-counter wrap behavior. */
    int nextInputScene() { return allocated + 1; }
    int allocate() { return ++allocated; }

    /** The new peer has received no World; pending/allocation are not reset. */
    void connectionChanged() { published = 0; }
    void pausedWithWorld(boolean hasWorld) { pending |= hasWorld; }
    void rejectedWorld() { pending = true; }

    /** Call only after queue acceptance and the existing remote-cache binding. */
    void acceptedWorld(Path save, boolean preloadWorld) {
        pending = false;
        published = allocated;
        advertisedSave = save;
        preload = preloadWorld;
    }

    boolean saveChanged(Path save) { return !Objects.equals(advertisedSave, save); }

    void clearTerrainFailure() { terrainFailed = false; }
    void revokeAdvertisedSave() { advertisedSave = null; }
    void failTerrain() { terrainFailed = true; }

    // Caller first checks peer identity/non-null. Keep the ack read after these
    // prerequisites; the readyScene field lives on that specific transport peer.
    boolean mayCompareRendererReceipt(boolean hasLevel) {
        return !pending && !terrainFailed && hasLevel && published != 0 && published == allocated;
    }
    boolean matchesRendererReceipt(int receipt) { return receipt == published; }

    static boolean canBridge(int height, boolean sameLevel, boolean terrainFailed) {
        return height > 0 && height <= BridgeWire.MAX_HEIGHT && !(sameLevel && terrainFailed);
    }

    static boolean canWrite(boolean streaming, boolean managed, boolean foreground,
                            boolean currentScene, boolean ready) {
        // Unmanaged replays have no owned desktop window. Preserve explicit opt-ins.
        return streaming && (!managed || (foreground && currentScene && ready));
    }
}
