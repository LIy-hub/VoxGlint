package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;

/** Owns the current transport and connection/SHM bindings. The host orders scene resets. */
final class BridgeConnectionSession {
    private final ConnectionBinding<LocalTransport, LocalTransport.Connection, ControlSharedMemory> binding
            = new ConnectionBinding<>();
    private final ConnectionAdvertisements<FarTerrainSettings> advertisements = new ConnectionAdvertisements<>();

    LocalTransport.Connection peer() { return binding.peer(); }
    ControlSharedMemory controlShm() { return binding.control(); }
    boolean selectionOutlineSupported() { return binding.selectionOutlineSupported(); }
    ConnectionAdvertisements<FarTerrainSettings> advertisements() { return advertisements; }

    void start() {
        if (!RendererProcess.autostartEnabled() && binding.transport() == null) {
            binding.setTransport(new LocalTransport(null));
        }
    }

    LocalTransport openSession(RendererProcess renderer) {
        binding.setTransport(new LocalTransport(renderer));
        return binding.transport();
    }

    void endTransport() {
        binding.transport().close();
        binding.setTransport(null);
    }

    void clearControl() { binding.clearControl(); }
    void adoptPeer(LocalTransport.Connection ready) { binding.adoptPeer(ready); }

    void closeTransport() {
        if (binding.transport() != null) {
            binding.transport().close(true);
        }
    }

    LocalTransport.Connection current(Minecraft minecraft) {
        if (binding.transport() != null && BridgePresentation.legacySingleWindow()) {
            BridgePresentation.updateStartupScreen(minecraft, binding.transport());
        }
        return binding.transport() == null ? null : binding.transport().current();
    }

    void resetAdvertisements() { advertisements.resetForConnection(); }
    void bindControl(LocalTransport.Connection ready) {
        binding.bindControl(ready, peer -> peer.controlShm,
                shm -> shm.supports(ControlSharedMemory.CAP_SELECTION_OUTLINE));
    }

    void publishAdvertisements(Minecraft minecraft, LocalTransport.Connection ready) {
        if (ready != null && BridgePresentation.canCapture(minecraft) && mayStream(ready)) {
            if (!advertisements.hasWindow()) {
                var window = minecraft.getWindow();
                if (!advertisements.publishWindow(window.getX(), window.getY(), window.getWidth(), window.getHeight(),
                        BridgePresentation.wantsSingleWindow(), ready::sendControl)) {
                    return;
                }
            }
            ConnectionAdvertisements.Video video = readVideoSettings(minecraft);
            if (advertisements.videoChanged(video)) advertisements.publishVideo(video, ready::sendControl);
            if (BridgePresentation.wantsSingleWindow()) {
                int fullscreen = McWindow.fullscreen(minecraft.getWindow()) ? 1 : 0;
                if (advertisements.fullscreenChanged(fullscreen)) advertisements.publishFullscreen(fullscreen, ready::sendControl);
            }
            int inputMode = inputConnection() == null ? 0 : RemoteControls.inputMode(minecraft);
            if (advertisements.inputChanged(inputMode)) advertisements.publishInput(inputMode, ready::sendControl);
        }
    }

    LocalTransport.Connection inputConnection() {
        RenderModeController mode = RenderModeController.INSTANCE;
        if ((mode.managesWindow() && !mode.acceptsRemoteInput(binding.peer()))
                || (BridgePresentation.wantsSingleWindow() && !BridgePresentation.isHidden())) {
            return null;
        }
        return presentationConnection();
    }

    boolean presentationActive() {
        // Loading a world must also complete while an already acquired window is in the background.
        var mode = RenderModeController.INSTANCE;
        return mode.managesWindow() ? mode.active() && presentationConnection() != null : inputConnection() != null;
    }

    boolean mayStream(LocalTransport.Connection peer) {
        return !RenderModeController.INSTANCE.managesWindow() || RenderModeController.INSTANCE.streams(peer);
    }

    LocalTransport.Connection presentationConnection() {
        return binding.presentationPeer(peer -> peer.viewport.packedSize() != 0, LocalTransport::current);
    }

    boolean unmanagedCloseRequested() {
        return binding.transport() != null && binding.transport().takeCloseRequest() != null && BridgePresentation.isHidden();
    }

    private static ConnectionAdvertisements.Video readVideoSettings(Minecraft minecraft) {
        int fps = minecraft.options.framerateLimit().get();
        int flags = (minecraft.options.enableVsync().get() ? 1 : 0)
                | (McClient.idleLimit().filter(limit -> limit.enabled(minecraft.options)).isPresent() ? 2 : 0);
        BridgeSettings.TerrainFiltering terrainFiltering = BridgeSettings.currentTerrainFiltering();
        int filtering = terrainFiltering.wireValue;
        int anisotropy = terrainFiltering == BridgeSettings.TerrainFiltering.ANISOTROPIC
                ? BridgeSettings.currentTerrainAnisotropy() : 1;
        return new ConnectionAdvertisements.Video(BridgeMath.clamp(minecraft.options.getEffectiveRenderDistance(), 2, BridgeWire.MAX_VIEW_DISTANCE),
                fps == BridgeWire.UNLIMITED_FPS ? 0 : fps, flags, filtering, anisotropy);
    }
}
