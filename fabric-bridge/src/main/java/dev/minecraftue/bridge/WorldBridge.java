package dev.minecraftue.bridge;

import dev.minecraftue.bridge.diag.InspectProbe;
import dev.minecraftue.bridge.diag.JsonWriter;
import dev.minecraftue.bridge.diag.MissedCaptureTracker;
import dev.minecraftue.bridge.diag.MotionSmoothnessProbe;
import dev.minecraftue.bridge.diag.StatusSnapshot;
import dev.minecraftue.bridge.diag.VoxGlintCommands;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.logging.LogUtils;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.multiplayer.ClientPacketListener;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.state.GameRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.storage.LevelResource;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.world.entity.Entity;
import org.joml.Quaternionf;
import org.joml.Vector3f;
import org.slf4j.Logger;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;
import java.util.function.Consumer;

public final class WorldBridge {
    public static final WorldBridge INSTANCE = new WorldBridge();
    private static final Logger LOGGER = LogUtils.getLogger();
    private final SceneCapture capture = new SceneCapture();
    private final MotionSmoothnessProbe motion = new MotionSmoothnessProbe();
    private long frameStarted, extractionStarted, dynamicStarted, renderStarted, cameraSampled;
    private double motionX, motionY, motionZ, motionFx, motionFy, motionFz;
    private boolean motionHasCamera, motionPaused, motionDetached;
    private Entity motionEntity;
    private long motionEpoch;
    private int motionTeleportEpoch;
    private static final int PERF_FRAME_CAP = 600;
    private static final long PERF_FINISH_GRACE_NS = TimeUnit.SECONDS.toNanos(5);
    private record PerfRequest(int id, LocalTransport.Connection peer, long localEnd, int requestedSeconds,
                               CompletableFuture<Map<String, Object>> result) {}
    private PerfRequest perfRequest;
    private long perfFinishDeadline;
    private int perfId;
    private final FarCacheLifecycle farCache = new FarCacheLifecycle();
    private final LodCapture lodCapture = new LodCapture();
    private final ControlHistory controlHistory = new ControlHistory();
    private final ControlCapture controlCapture = new ControlCapture(controlHistory);
    private ClientLevel level;
    private final BridgeConnectionSession session = new BridgeConnectionSession();
    private final ScenePublication scenePublication = new ScenePublication();
    private boolean sceneBridged;
    private boolean compiledSectionNotified;
    private LocalPlayer pendingRespawn;
    private final VisualEffectsCapture visualEffects = new VisualEffectsCapture(session, controlHistory);
    private final CameraCapture cameraCapture = new CameraCapture(session, controlHistory, controlCapture, visualEffects);

    private WorldBridge() {}

    public static void applyStartupNearRequest(Minecraft minecraft) {
        var renderDistance = minecraft.options.renderDistance();
        int previous = renderDistance.get();
        var request = FarTerrainSettings.current().contractRequest(previous);
        if (request.nearSource() == FarTerrainSettings.ConfigSource.MINECRAFT_OPTIONS_OR_DEFAULT) return;
        if (renderDistance.values().validateValue(request.nearRd()).filter(rd -> rd == request.nearRd()).isEmpty()) {
            LOGGER.warn("VoxGlint LOD startup view distance {} from {} is outside the vanilla option range; keeping {}",
                    request.nearRd(), request.nearSource(), previous);
            return;
        }
        renderDistance.set(request.nearRd());
        LOGGER.info("VoxGlint LOD startup view distance from {}: {} -> {}",
                request.nearSource(), previous, renderDistance.get());
    }

    public void start() {
        BridgeSettings.read();
        session.start();
    }

    LocalTransport openSession(RendererProcess renderer) {
        return session.openSession(renderer);
    }

    void pauseWrites() {
        farCache.pauseWrites();
    }

    void endSession() {
        lodCapture.suspendExternalLod(session.peer());
        farCache.endSession();
        session.endTransport();
        level = null;
        session.clearControl();
        session.adoptPeer(null);
        sceneBridged = false;
        capture.endSessionStreams();
        farCache.clearDirty();
    }

    public void close() {
        lodCapture.suspendExternalLod(session.peer());
        farCache.close();
        capture.closeStreams();
        session.closeTransport();
    }

    private void refreshConnection(Minecraft minecraft) {
        LocalTransport.Connection ready = session.current(minecraft);
        if (session.peer() != ready) {
            lodCapture.suspendExternalLod(session.peer());
            farCache.connectionChanging();
            session.adoptPeer(ready);
            scenePublication.connectionChanged();
            RenderModeController.INSTANCE.connect(ready);
            level = null;
            session.resetAdvertisements();
            lodCapture.resetAdvertised();
            session.bindControl(ready);
            capture.resetWorldStreams();
            scenePublication.clearTerrainFailure();
            capture.resetEnvironment();
            controlHistory.resetView();
            visualEffects.resetScene();
        }
        session.publishAdvertisements(minecraft, ready);
    }

    static final class TerrainPolicy {
        private TerrainPolicy() {}

        static boolean canBridge(int height, boolean sameLevel, boolean terrainFailed) {
            return ScenePublication.canBridge(height, sameLevel, terrainFailed);
        }

        static boolean canWrite(boolean streaming, boolean managed, boolean foreground,
                                boolean currentScene, boolean ready) {
            return ScenePublication.canWrite(streaming, managed, foreground, currentScene, ready);
        }
    }

    boolean connectedWithoutFluidHabitat() {
        var peer = session.peer();
        return peer != null && !peer.controlShm.supports(ControlSharedMemory.CAP_FLUID_HABITAT);
    }

    private boolean rendererSceneReady(LocalTransport.Connection peer) {
        return peer != null && peer == session.peer() && scenePublication.mayCompareRendererReceipt(level != null)
                && scenePublication.matchesRendererReceipt(peer.readyScene);
    }

    private boolean mayStartWrites(boolean streaming, ClientLevel currentLevel) {
        var mode = RenderModeController.INSTANCE;
        return TerrainPolicy.canWrite(streaming, mode.managesWindow(), mode.allowsNewWrites(session.peer()),
                currentLevel != null && level == currentLevel, rendererSceneReady(session.peer()));
    }

    public void tick(Minecraft minecraft) {
        if (!SessionPerf.ACTIVE) { tickBridge(minecraft); return; }
        long begin = System.nanoTime();
        try { tickBridge(minecraft); } finally { SessionPerf.span("fabricTick", begin); }
    }

    private void tickBridge(Minecraft minecraft) {
        FarTerrainControls.openRequestedScreen(minecraft);
        refreshConnection(minecraft);
        boolean streaming = presentationConnection() != null && (RenderModeController.INSTANCE.managesWindow()
                ? RenderModeController.INSTANCE.streams(session.peer()) : inputConnection() != null);
        var farTerrain = FarTerrainSettings.current();
        ClientLevel currentLevel = minecraft.player != null ? minecraft.level : null;
        boolean mayWrite = mayStartWrites(streaming, currentLevel);
        if (!mayWrite) farCache.suspendPreload();
        // The path may be read for warm-up. Opening the writer and taking new snapshots
        // require a separate grant, including on the column unload path.
        boolean useCache = farTerrain.allowsCache(streaming) && currentLevel != null
                && TerrainPolicy.canBridge(currentLevel.getHeight(), currentLevel == level, scenePublication.terrainFailed());
        farCache.tick(minecraft, useCache, mayWrite);
        if (!streaming) {
            lodCapture.suspendExternalLod(session.peer());
            farCache.notStreaming();
            scenePublication.pausedWithWorld(level != null);
            return;
        }
        if (session.peer().controlShm.supports(ControlSharedMemory.CAP_CLIPMAP_SETTINGS)) {
            FarTerrainSettings settings = farTerrain;
            if (!settings.allowsGeneration()) farCache.suspendPreload();
            // Keep the initial settings ahead of World in the reliable terrain queue.
            if (session.advertisements().farChanged(settings)
                    && !session.advertisements().publishFar(settings, settings::encode, session.peer()::sendTerrain)) {
                return;
            }
        }
        var listener = minecraft.getConnection();
        boolean restartForRespawn = pendingRespawn != null && pendingRespawn == minecraft.player
                && listener != null && !McView.loaded(listener);
        if (restartForRespawn && McView.compiled(listener) == null) {
            // The server sends the respawn position before it starts the client's chunk wait.
            publishControlState(minecraft, true);
            return;
        }
        pendingRespawn = null;

        if (currentLevel != null && currentLevel.getHeight() > BridgeWire.MAX_HEIGHT) {
            currentLevel = null;
        }
        BlockStateModelSet currentModels = currentLevel == null ? null : McTerrain.models(minecraft);
        var currentAtlas = currentLevel == null ? null : McAtlas.blocks(minecraft);
        Object currentTexture = currentAtlas == null ? null : McAtlas.generation(currentAtlas);
        Path remoteSave = currentLevel == null ? null : farCache.saveRoot(currentLevel);
        SceneCaptureHistory.MeshOptions currentOptions = new SceneCaptureHistory.MeshOptions(minecraft.options.ambientOcclusion().get(),
                McTerrain.cutoutLeaves(minecraft), minecraft.options.biomeBlendRadius().get(),
                BridgeSettings.connectedGlassEnabled(), BridgeSettings.cullInnerLeavesEnabled());
        if (scenePublication.pending() || restartForRespawn || level != currentLevel || farCache.needsWorldRefresh()
                || scenePublication.saveChanged(remoteSave)
                || (currentLevel != null && capture.basisChanged(currentModels, currentTexture, currentOptions))) {
            lodCapture.suspendExternalLod(session.peer());
            pauseWrites();
            level = currentLevel;
            capture.selectBasis(currentModels, currentTexture, currentOptions);
            capture.resetWorldStreams();
            compiledSectionNotified = false;
            lodCapture.resetAdvertised();
            scenePublication.clearTerrainFailure();
            capture.resetEnvironment();
            controlHistory.resetView();
            visualEffects.resetScene();
            controlHistory.bumpOverride();
            controlHistory.noteTeleport();
            session.peer().changeInputScene(scenePublication.nextInputScene());
            var server = minecraft.getSingleplayerServer();
            var serverLevel = (server != null && level != null) ? server.getLevel(level.dimension()) : null;
            boolean hasSeed = serverLevel != null;
            long worldSeed = hasSeed ? serverLevel.getSeed() : 0L;
            byte[] save = null;
            byte[] dimension = null;
            if (level != null && session.peer().controlShm.supports(ControlSharedMemory.CAP_WORLD_SAVE)) {
                dimension = McWorld.id(level.dimension()).toString().getBytes(StandardCharsets.UTF_8);
                Path saveRoot = serverLevel != null ? server.getWorldPath(LevelResource.ROOT).toAbsolutePath().normalize()
                        : remoteSave;
                save = saveRoot != null ? saveRoot.toString().getBytes(StandardCharsets.UTF_8) : new byte[0];
                if (save.length > BridgeWire.MAX_WORLD_SAVE_PATH_BYTES) {
                    save = new byte[0];
                }
            }
            boolean hasSaveInfo = dimension != null && dimension.length <= BridgeWire.MAX_WORLD_DIMENSION_BYTES;
            int metadataBytes = hasSaveInfo ? 4 + save.length + dimension.length : 0;
            FluidProfiles profiles;
            try {
                profiles = level != null && session.peer().controlShm.supports(ControlSharedMemory.CAP_FLUID_PROFILES)
                        ? FluidProfiles.load(minecraft.getResourceManager(), session.peer().controlShm.supports(ControlSharedMemory.CAP_LAVA),
                                session.peer().controlShm.supports(ControlSharedMemory.CAP_FLUID_APPEARANCE))
                        : FluidProfiles.EMPTY;
            } catch (RuntimeException failure) {
                fallBackToMinecraft(minecraft, failure);
                return;
            }
            int topologyFlag = capture.beginWaterGrid(level != null &&
                    session.peer().controlShm.supports(ControlSharedMemory.CAP_FLUID_TOPOLOGY),
                    session.peer().controlShm.supports(ControlSharedMemory.CAP_FLUID_REVISIONS),
                    session.peer().controlShm.supports(ControlSharedMemory.CAP_FLUID_HABITAT));
            ByteBuffer world = BridgeWire.frame(BridgeWire.WORLD, 21 + metadataBytes).putInt(scenePublication.allocate())
                    .putInt(level == null ? 0 : McWorld.minY(level)).putInt(level == null ? 0 : level.getHeight())
                    .put((byte) ((hasSeed ? 1 : 0) | profiles.worldFlags() | topologyFlag)).putLong(worldSeed);
            if (hasSaveInfo) {
                world.putShort((short) save.length).putShort((short) dimension.length).put(save).put(dimension);
            }
            boolean dirtyChunks = hasSaveInfo && save.length > 0
                    && session.peer().controlShm.supports(ControlSharedMemory.CAP_DIRTY_CHUNKS);
            if (!farCache.enqueueWorld(session.peer(), scenePublication, world, dirtyChunks, remoteSave)) {
                return;
            }
            scenePublication.acceptedWorld(remoteSave, dirtyChunks && serverLevel != null);
            farCache.selectDirty(dirtyChunks ? serverLevel : null, scenePublication.allocated());
            publishControlState(minecraft, false);
            if (level != null) {
                try {
                    capture.start(minecraft, currentLevel, currentAtlas, session, profiles);
                } catch (RuntimeException failure) {
                    fallBackToMinecraft(minecraft, failure);
                }
            }
        }
        publishControlState(minecraft, true);
        if (level == null || scenePublication.terrainFailed() || session.advertisements().video() == null) {
            return;
        }
        lodCapture.updateVoxyIngest(minecraft, level, sceneBridged, scenePublication);
        if (listener != null && session.peer().controlShm.supports(ControlSharedMemory.CAP_LOD_CONTRACT)
                && !lodCapture.publishContract(minecraft, listener, farTerrain, session.peer(), scenePublication, session.advertisements())) {
            return;
        }
        var externalLod = lodCapture.updateExternalLod(minecraft, currentTexture, farTerrain, session.peer(), level, scenePublication, session.advertisements());
        if (mayWrite && mayStartWrites(streaming, currentLevel) && farTerrain.allowsGeneration() && scenePublication.preload()
                && session.peer().controlShm.supports(ControlSharedMemory.CAP_CLIPMAP_SETTINGS)
                && (externalLod == null || !externalLod.pausesBuiltinPrefetch(scenePublication.allocated()))) {
            farCache.requestPreload(minecraft, level, () -> session.advertisements().video().viewDistance());
        } else {
            farCache.suspendPreload();
        }
        farCache.publish(session.peer(), scenePublication.allocated());
        capture.requestEnvironmentSample();
        if (!compiledSectionNotified && rendererSceneReady(session.peer()) && listener != null && presentationActive()) {
            // Replace the vanilla compiled-section signal with confirmation from the renderer owning the scene.
            Runnable ready = McView.compiled(listener);
            if (ready != null) {
                ready.run();
                compiledSectionNotified = true;
            }
        }

        try {
            capture.tick(minecraft, level, session, scenePublication);
        } catch (RuntimeException failure) {
            fallBackToMinecraft(minecraft, failure);
        }
    }

    private void fallBackToMinecraft(Minecraft minecraft, RuntimeException failure) {
        LOGGER.error("Minecraft UE terrain export failed, rendering this world in Minecraft", failure);
        lodCapture.suspendExternalLod(session.peer());
        farCache.cacheFallback();
        // The empty World below already revoked its save path. Don't restart this failed
        // scene next tick just because the cache no longer returns a path.
        scenePublication.revokeAdvertisedSave();
        farCache.suspendPreload();
        scenePublication.failTerrain();
        capture.fallbackStreams();
        controlHistory.resetView();
        visualEffects.resetScene();
        controlHistory.bumpOverride();
        session.peer().changeInputScene(scenePublication.nextInputScene());
        session.peer().sendTerrain(BridgeWire.frame(BridgeWire.WORLD, 12).putInt(scenePublication.allocate()).putLong(0).flip());
        farCache.clearDirty();
        clearVisualEffectsIfConnected();
        publishControlState(minecraft, false);
    }

    public void onServerForcedLook(Minecraft minecraft) {
        controlHistory.noteTeleport();
        publishControlState(minecraft, false, true);
    }

    public void onServerPositionSync(Minecraft minecraft) {
        controlHistory.noteTeleport();
        publishControlState(minecraft, false, false);
    }

    public void onTeleport(Minecraft minecraft) {
        controlHistory.clearEyeHeight();
        controlHistory.noteTeleport();
        publishControlState(minecraft, false, true);
    }

    public void onServerRespawn(Minecraft minecraft) {
        onTeleport(minecraft);
        // An in-dimension respawn replaces the player and starts a new load on the same ClientLevel.
        pendingRespawn = level != null && level == minecraft.level && !scenePublication.terrainFailed() ? minecraft.player : null;
    }

    public void syncControlState(Minecraft minecraft) {
        publishControlState(minecraft, false, false);
    }

    public void requestLookSync(Minecraft minecraft) {
        publishControlState(minecraft, false, true);
    }

    public void updateHandEquip(float mainHeight, float offHeight) {
        controlHistory.updateHandEquip(mainHeight, offHeight);
    }

    boolean canUseZeroLatencyLook(Minecraft minecraft) {
        return controlCapture.canUseZeroLatencyLook(minecraft, session.controlShm(), level, scenePublication.terrainFailed());
    }

    boolean applyZeroLatencyLook(Minecraft minecraft, int activeCapture, LocalTransport.Connection peer) {
        return controlCapture.applyZeroLatencyLook(minecraft, activeCapture, peer, session.controlShm(), level,
                scenePublication.terrainFailed(), scenePublication.allocated());
    }

    private void publishControlState(Minecraft minecraft, boolean advanceTick) {
        publishControlState(minecraft, advanceTick, false);
    }

    private void publishControlState(Minecraft minecraft, boolean advanceTick, boolean bumpOverride) {
        controlCapture.publishControlState(minecraft, advanceTick, bumpOverride, session.controlShm(), level,
                scenePublication.terrainFailed(), scenePublication.allocated(), session.selectionOutlineSupported());
    }

    LocalTransport.Connection inputConnection() {
        return session.inputConnection();
    }

    private boolean presentationActive() {
        return session.presentationActive();
    }

    private boolean mayStream(LocalTransport.Connection peer) {
        return session.mayStream(peer);
    }

    void deliverFileDrops(Minecraft minecraft, LocalTransport.Connection peer) {
        LocalTransport.DroppedFiles drop;
        while ((drop = peer.fileDrops.poll()) != null) {
            if (drop.scene() == scenePublication.allocated() && McClient.overlay(minecraft) == null && McClient.screen(minecraft) != null) {
                McClient.screen(minecraft).onFilesDrop(drop.paths());
            }
        }
    }

    private LocalTransport.Connection presentationConnection() {
        return session.presentationConnection();
    }

    public boolean suppressInactiveWindowPause(Minecraft minecraft) {
        // Vanilla updates the pause flag after rendering. Closing the menu must suppress the focus check immediately.
        return presentationActive() && RemoteControls.gameplayScreen(minecraft);
    }

    public void beginClientFrame(Minecraft minecraft) {
        // Both renderFrame(false) and legacy runTick(false) can run during the integrated
        // server save after stop(). A closing renderer must not trigger a native redraw.
        if (!minecraft.isRunning()) return;
        long now = System.nanoTime();
        if (frameStarted != 0) {
            SessionPerf.frame(frameStarted, extractionStarted, dynamicStarted, renderStarted, now);
            motion.sample(motionHasCamera ? cameraSampled : frameStarted, motionEpoch, motionPaused || !motionHasCamera,
                    motionX, motionY, motionZ, motionFx, motionFy, motionFz,
                    elapsed(frameStarted, extractionStarted), elapsed(extractionStarted, dynamicStarted),
                    elapsed(dynamicStarted, renderStarted), elapsed(renderStarted, now));
        }
        frameStarted = now;
        extractionStarted = dynamicStarted = renderStarted = 0;
        motionHasCamera = false;
        motionPaused = minecraft.isPaused() || minecraft.level == null;
        if (InspectProbe.INSTANCE.inFrame()) VoxGlintCommands.finishInspect(minecraft, "frame-ended-before-capture");
        VoxGlintCommands.poll(minecraft, now);
        refreshConnection(minecraft);
        pollPerfResults(now);
        RenderModeController mode = RenderModeController.INSTANCE;
        if (!mode.managesWindow()) {
            BridgePresentation.beforeFrame(minecraft);
        }
        LocalTransport.Connection peer = presentationConnection();
        boolean closeRequested = mode.managesWindow() ? mode.consumeGameClose()
                : session.unmanagedCloseRequested();
        if (closeRequested) {
            minecraft.stop();
            return;
        }
        boolean ready = !scenePublication.pending() && (minecraft.level == null ? level == null
                : minecraft.player != null && level == minecraft.level && rendererSceneReady(peer));
        if (ready && minecraft.level != null && (mode.managesWindow() ? mode.streams(peer) : inputConnection() != null)) {
            try {
                capture.publishReadyEdit(peer, scenePublication.allocated(), minecraft.level);
            } catch (RuntimeException failure) {
                fallBackToMinecraft(minecraft, failure);
                ready = false;
            }
        }
        mode.update(minecraft, peer, scenePublication.published(), ready);
        if (mode.managesWindow() && !mayStartWrites(mode.streams(peer), minecraft.player == null ? null : minecraft.level)) {
            // Focus, world and session changes can precede the next game tick.
            pauseWrites();
        }
        if (perfRequest != null) {
            BridgeLatencyCapture.frameContext(session.peer(), scenePublication.allocated(), mode.managesWindow() && mode.acceptsRemoteInput(peer));
        }
    }

    public boolean beginRenderFrame(Minecraft minecraft, boolean renderLevel) {
        extractionStarted = System.nanoTime();
        LocalTransport.Connection peer = presentationConnection();
        RenderModeController mode = RenderModeController.INSTANCE;
        if (mode.managesWindow()) {
            if (!mode.capturesHud(peer)) {
                peer = null;
            }
        } else {
            if (!BridgePresentation.canCapture(minecraft)) {
                peer = null;
            }
            BridgePresentation.update(minecraft, peer);
        }
        UiCapture.INSTANCE.setConnection(peer);
        sceneBridged = (mode.managesWindow() ? mode.ownsWorld() : inputConnection() != null)
                && renderLevel && minecraft.level != null && minecraft.player != null
                && TerrainPolicy.canBridge(minecraft.level.getHeight(), minecraft.level == level, scenePublication.terrainFailed());
        var externalLod = peer == null ? null : peer.externalLod();
        boolean externallyOwned = sceneBridged && level == minecraft.level && externalLod != null
                && peer.readyScene == scenePublication.allocated() && externalLod.ownsScene(scenePublication.allocated());
        if (externallyOwned != ExternalLodHooks.renderOwned()) ExternalLodHooks.nativeOwnership(externallyOwned);
        if (InspectProbe.INSTANCE.pending()) {
            var atlas = capture.blockAtlasLayout();
            var probe = InspectProbe.INSTANCE;
            probe.begin(minecraft, sceneBridged, scenePublication.allocated(), rendererSceneReady(session.peer()), atlas == null ? null : atlas.scaleShift());
            if (probe.blockPosition() != null && sceneBridged && level == minecraft.level) {
                LodPublicationHistory.NearRange range = lodCapture.advertisedNearRange();
                probe.event("terrain-section", "state", capture.sectionStatus(SectionPos.of(probe.blockPosition())),
                        "clipmapSettings", session.advertisements().hasFarSettings(), "nearRange", range == null ? null : JsonWriter.object(
                                "effective", range.effective(), "option", range.option(), "server", range.server(), "reasons", range.reasons()));
            }
        }
        return sceneBridged;
    }

    private static long elapsed(long start, long end) {
        return start == 0 || end < start ? -1 : end - start;
    }

    public boolean isSceneBridged() { return sceneBridged; }

    ExternalLodStream.Status externalLodStatus() {
        return lodCapture.externalLodStatus(session.peer());
    }

    public boolean supportsVisualEffectsShm() {
        return session.controlShm() != null && session.controlShm().supports(ControlSharedMemory.CAP_VISUAL_EFFECTS_SHM);
    }

    public boolean supportsCameraBobRigid() {
        return session.controlShm() != null && session.controlShm().supports(ControlSharedMemory.CAP_CAMERA_BOB_RIGID);
    }

    public boolean supportsScreenEffects() {
        return session.controlShm() != null && session.controlShm().supports(ControlSharedMemory.CAP_SCREEN_EFFECTS_V1);
    }

    /** Returns -1 for a hidden counter and 0 while its FPS sample is unavailable. */
    public float outputFps() {
        return session.controlShm() != null && debugStats() != null ? session.controlShm().readOutputFps(scenePublication.allocated()) : -1;
    }

    public void atlasAnimated(TextureAtlas atlas) {
        capture.atlasAnimated(atlas);
    }

    public void captureDynamic(Minecraft minecraft, Camera camera, GameRenderState renderState, McFrameTime delta,
                               Consumer<PoseStack> handEffects, boolean forceAuthoritative) {
        String result = "bridge-scene-unavailable";
        try {
            if (sceneBridged && !scenePublication.terrainFailed() && session.peer() != null && level != null && minecraft.level == level
                    && minecraft.player != null && session.peer().readyScene == scenePublication.allocated()) {
                result = "capture-error";
                capture.captureDynamic(session.peer(), scenePublication.allocated(), minecraft, level, camera, renderState, delta,
                        handEffects, forceAuthoritative);
                result = "bridge-frame";
            }
        } catch (RuntimeException failure) {
            if (MissedCaptureTracker.hooksEnabled) {
                MissedCaptureTracker.note(MissedCaptureTracker.Reason.RENDER_EXCEPTION, failure.getClass().getName(), 1);
            }
            if (InspectProbe.INSTANCE.inFrame()) InspectProbe.INSTANCE.event("render-exception", "type", failure.getClass().getName());
            throw failure;
        } finally {
            renderStarted = System.nanoTime();
            if (InspectProbe.INSTANCE.inFrame()) VoxGlintCommands.finishInspect(minecraft, result);
        }
    }

    public void beginVisualEffectsFrame() {
        visualEffects.beginFrame();
    }

    public void clearVisualEffectsIfConnected() {
        if (!sceneBridged && extractionStarted != 0 && renderStarted == 0) {
            dynamicStarted = renderStarted = System.nanoTime();
            if (InspectProbe.INSTANCE.inFrame()) VoxGlintCommands.finishInspect(Minecraft.getInstance(), "native-frame");
        }
        visualEffects.clearIfConnected(sceneBridged, scenePublication);
    }

    public void updateMenuBlurAndRepublish(float blurRadius) {
        visualEffects.updateMenuBlurAndRepublish(blurRadius);
    }

    public boolean publishVisualEffects(Minecraft client, GameRenderer renderer, GameRenderState renderState,
                                        McFrameTime delta,
                                        boolean bobValid, Vector3f bobTrans, Quaternionf bobRot, float bobScaleX) {
        dynamicStarted = System.nanoTime();
        if (!sceneBridged || scenePublication.terrainFailed() || session.peer() == null || level == null || client.level != level
                || client.player == null || session.peer().readyScene != scenePublication.allocated()) {
            clearVisualEffectsIfConnected();
            return false;
        }
        return visualEffects.publish(client, renderer, renderState, delta, bobValid, bobTrans, bobRot, bobScaleX, level, scenePublication, capture.fluids());
    }

    public List<dev.minecraftue.bridge.translator.TranslatorDiagnosticsSnapshot> translatorDiagnostics() {
        return capture.translatorDiagnostics();
    }

    public boolean retryTranslator(String id) {
        return capture.retryTranslator(id);
    }

    public CompletableFuture<Long> clearFarCache() {
        return farCache.clearCurrentCache();
    }

    void suspendFarCache() { farCache.suspendCache(); }

    public MotionSmoothnessProbe.Summary diagnosticsMotion(long start, long end) {
        return motion.summarize(start, end);
    }

    public Map<String, Object> diagnosticsTranslators() {
        return JsonWriter.object("translators", translatorDiagnostics(), "claims", capture.claimStats(),
                "captureOutcomes", capture.translatorOutcomes(),
                "claimsByTranslator", capture.translatorClaims());
    }

    public StatusSnapshot diagnosticsStatus(long start, long end) {
        long capabilities = session.controlShm() == null ? 0 : session.controlShm().peerCapabilities();
        var atlas = capture.blockAtlasLayout();
        var cache = farCache.remoteStats();
        var preload = farCache.preloadStats(Minecraft.getInstance().getSingleplayerServer());
        var translators = translatorDiagnostics();
        var presentation = RenderModeController.INSTANCE;
        var lodStatus = externalLodStatus();
        var status = JsonWriter.object("protocol", BridgeWire.VERSION, "capabilitiesHex", "0x" + Long.toHexString(capabilities),
                "presentation", presentation.diagnostic(),
                "compatibility", BridgeCompatibility.snapshot(session.peer(), lodStatus, presentation.active()),
                "capabilities", capabilities, "perfCaptureControl", (capabilities & ControlSharedMemory.CAP_PERF_CAPTURE_CONTROL) != 0,
                "connected", session.peer() != null, "scene", scenePublication.allocated(), "sceneReady", rendererSceneReady(session.peer()),
                "compiledSectionNotified", compiledSectionNotified, "sceneBridged", sceneBridged,
                "hud", UiCapture.INSTANCE.diagnosticPath(), "atlasScaleShift", atlas == null ? null : atlas.scaleShift(),
                "rendererFps", outputFps(), "dynamic", capture.dynamicDiagnostics(),
                "externalLod", lodStatus.asMap(),
                "voxyIngest", lodCapture.voxyDiagnostics(),
                "remoteCache", JsonWriter.object("requested", FarTerrainSettings.current().cacheMultiplayer(),
                        "recording", cache.recording(), "snapshots", cache.snapshots(),
                        "writtenChunks", cache.writtenChunks(), "queueDepth", cache.queueDepth(),
                        "estimatedDiskBytes", cache.estimatedDiskBytes(), "dropped", cache.dropped(), "activePath", cache.activePath()),
                "integratedPreloader", JsonWriter.object("requested", FarTerrainSettings.current().generateUnexplored(),
                        "maxRadius", IntegratedChunkPreloader.maxRadius(), "submitted", preload.submitted(),
                        "generated", preload.generated(), "skippedOnDisk", preload.skippedOnDisk(),
                        "inFlight", preload.inFlight(), "throttle", preload.throttle()),
                "translators", JsonWriter.object("registered", translators.size(),
                        "active", translators.stream().filter(t -> t.status() ==
                                dev.minecraftue.bridge.translator.TranslatorDiagnosticsSnapshot.Status.ACTIVE).count(),
                        "errors", translators.stream().mapToLong(t -> t.totalErrors()).sum(), "claims", capture.claimStats()));
        return new StatusSnapshot(status, motion.summarize(start, end));
    }

    public CompletableFuture<Map<String, Object>> beginPerfCapture(int seconds, long localEnd) {
        LocalTransport.Connection peer = session.peer();
        if (peer == null || !peer.controlShm.supports(ControlSharedMemory.CAP_PERF_CAPTURE_CONTROL)) {
            return CompletableFuture.completedFuture(perfUnavailable(peer == null ? "disconnected" : "unsupported", seconds));
        }
        if (perfRequest != null) return CompletableFuture.completedFuture(perfUnavailable("busy", seconds));
        if (++perfId == 0) ++perfId;
        if (!peer.sendControl(BridgeWire.perfCaptureControl(perfId, 1, 1, PERF_FRAME_CAP))) {
            return CompletableFuture.completedFuture(perfUnavailable("send-failed", seconds));
        }
        var future = new CompletableFuture<Map<String, Object>>();
        perfFinishDeadline = 0;
        perfRequest = new PerfRequest(perfId, peer, localEnd, seconds, future);
        if (peer.controlShm.supports(ControlSharedMemory.CAP_FRAME_TIMING)) {
            int requestId = perfId;
            peer.timingRequest = requestId;
            BridgeLatencyCapture.start(peer, requestId, scenePublication.allocated());
            capture.timeEdits(perfId);
            future.whenComplete((result, failure) -> {
                if (peer.timingRequest == requestId) {
                    peer.timingRequest = 0;
                    capture.timeEdits(0);
                }
            });
        }
        return future;
    }

    private static Map<String, Object> perfUnavailable(String state, int seconds) {
        return JsonWriter.object("state", state, "requestedSeconds", seconds, "frameCapReached", false);
    }

    public void finishPerfCapture() {
        pollPerfResults(System.nanoTime());
    }

    private void pollPerfResults(long now) {
        if (session.peer() != null) {
            BridgeWire.PerfCaptureResult result;
            while ((result = session.peer().pollPerfCaptureResult()) != null) {
                if (perfRequest != null && perfRequest.peer == session.peer() && perfRequest.id == result.requestId()
                        && result.status() != 1) {
                    var request = perfRequest;
                    perfRequest = null;
                    String state = switch (result.status()) {
                        case 0 -> "complete";
                        case 2 -> "busy";
                        case 3 -> "invalid";
                        case 4 -> "cancelled";
                        case 5 -> "failed";
                        case 6 -> "idle";
                        default -> "unknown";
                    };
                    BridgeLatencyCapture.finish(request.peer, request.id);
                    request.result.complete(JsonWriter.object("state", state, "requestId", Integer.toUnsignedLong(request.id),
                            "targetFrames", PERF_FRAME_CAP, "requestedSeconds", request.requestedSeconds,
                            "frameCapReached", result.status() == 0 && result.capturedFrames() == PERF_FRAME_CAP,
                            "mode", result.mode(), "capturedFrames", result.capturedFrames(),
                            "avgFrameMs", result.avgFrameMs(), "p95FrameMs", result.p95FrameMs(),
                            "avgGpuMs", result.avgGpuMs(), "directory", result.path(),
                            "summaryFile", result.path().isEmpty() ? null : "summary.json"));
                }
            }
        }
        var request = perfRequest;
        if (request == null) return;
        boolean connected = request.peer == session.peer();
        if (connected && perfFinishDeadline == 0 && now - request.localEnd >= 0) {
            connected = session.peer().sendControl(BridgeWire.perfCaptureControl(request.id, 2, 2, 0));
            perfFinishDeadline = System.nanoTime() + PERF_FINISH_GRACE_NS;
            if (connected) {
                CompletableFuture.delayedExecutor(PERF_FINISH_GRACE_NS, TimeUnit.NANOSECONDS, Minecraft.getInstance())
                        .execute(() -> {
                            if (perfRequest == request) pollPerfResults(System.nanoTime());
                        });
            }
        }
        if (!connected || (perfFinishDeadline != 0 && now - perfFinishDeadline >= 0)) {
            perfRequest = null;
            if (connected) session.peer().sendControl(BridgeWire.perfCaptureControl(request.id, 2, 0, 0));
            BridgeLatencyCapture.finish(request.peer, request.id);
            request.result.complete(JsonWriter.object("state", connected ? "timeout" : "disconnected",
                    "requestId", Integer.toUnsignedLong(request.id), "targetFrames", PERF_FRAME_CAP,
                    "requestedSeconds", request.requestedSeconds, "frameCapReached", false));
        }
    }

    public DebugStats debugStats() {
        if (!sceneBridged || session.peer() == null) {
            return null;
        }
        DebugStats stats = session.peer().debugStats;
        return stats != null && stats.scene() == scenePublication.allocated() && System.nanoTime() - stats.receivedAt() < 1_000_000_000L
                ? stats : null;
    }

    public record DebugStats(int scene, float frameMs, int loadedSections, int pendingSections, int receivedColumns,
                             int viewDistance, int fpsLimit, boolean vsync,
                             int panelBottom, long receivedAt) {
        public int panelInset(int guiHeight) {
            return (int) Math.ceil(guiHeight * (panelBottom / 65535.0));
        }
    }

    public void blockChanged(ClientLevel changedLevel, BlockPos pos) {
        if (changedLevel == level) SessionPerf.counter("block", scenePublication.allocated(), 1, 0);
        farCache.changed(changedLevel, SectionPos.of(pos).chunk());
        capture.blockChanged(changedLevel, pos);
        lodCapture.blockChanged(changedLevel, pos);
        if (level == changedLevel) {
            capture.blockWeatherChanged(pos);
        }
    }

    public void lightChanged(ClientLevel changedLevel, SectionPos section) {
        farCache.changed(changedLevel, section.chunk());
        capture.lightChanged(changedLevel, section);
        lodCapture.lightChanged(changedLevel, section);
    }

    public void chunkReplaced(LevelChunk chunk) {
        farCache.changed(chunk);
        capture.chunkReplaced(chunk);
        lodCapture.chunkChanged(chunk);
        if (level == chunk.getLevel()) {
            capture.chunkWeatherChanged(chunk.getPos());
        }
    }

    public void chunkStorageChanged(ClientLevel world, ChunkPos center) {
        capture.storageChanged(world, center, level == world);
    }

    public void chunkBiomesChanged(LevelChunk chunk) {
        capture.chunkReplaced(chunk);
        farCache.changed(chunk);
        lodCapture.chunkChanged(chunk);
        if (level == chunk.getLevel()) {
            capture.chunkWeatherChanged(chunk.getPos());
        }
    }

    public void chunkDropped(ClientLevel changedLevel, ChunkPos pos) {
        farCache.dropped(changedLevel, pos);
        lodCapture.chunkDropped(changedLevel, pos);
        if (level != changedLevel) return;
        capture.chunkDropped(pos);
    }

    RemoteChunkCache.Stats remoteCacheStats() {
        return farCache.remoteStats();
    }

    public void captureCamera(Camera camera, CameraRenderState state, float partialTick) {
        if (extractionStarted != 0 && renderStarted == 0 && state.initialized && !state.isPanoramicMode
                && camera == McView.main(Minecraft.getInstance().gameRenderer)) {
            Entity entity = McView.entity(camera);
            boolean detached = camera.isDetached();
            if (entity != motionEntity || controlHistory.teleportEpoch() != motionTeleportEpoch || detached != motionDetached) {
                motionEpoch++;
                motionEntity = entity;
                motionTeleportEpoch = controlHistory.teleportEpoch();
                motionDetached = detached;
            }
            var forward = McView.forward(camera);
            motionX = state.pos.x;
            motionY = state.pos.y;
            motionZ = state.pos.z;
            motionFx = forward.x();
            motionFy = forward.y();
            motionFz = forward.z();
            cameraSampled = System.nanoTime();
            motionHasCamera = true;
        }
        cameraCapture.capture(camera, state, partialTick, level, scenePublication);
    }

    public void captureEnvironment(Minecraft client, Camera camera, CameraRenderState state, float partialTick) {
        capture.captureEnvironment(client, camera, state, partialTick, level, session, scenePublication);
    }
}
