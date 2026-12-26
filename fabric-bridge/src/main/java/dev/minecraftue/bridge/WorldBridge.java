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
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.InteractionHand;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.storage.LevelResource;
import net.minecraft.world.phys.BlockHitResult;
import net.minecraft.world.phys.HitResult;
import net.minecraft.world.phys.Vec3;
import net.minecraft.world.phys.shapes.CollisionContext;
import net.minecraft.world.phys.shapes.VoxelShape;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.resources.Identifier;
import net.minecraft.tags.FluidTags;
import net.minecraft.util.Mth;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.level.GameType;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.border.WorldBorder;
import net.minecraft.world.level.material.FogType;
import org.joml.Quaternionf;
import org.joml.Vector3f;
import org.joml.Vector3fc;
import org.slf4j.Logger;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;
import java.util.function.Consumer;

public final class WorldBridge {
    public static final WorldBridge INSTANCE = new WorldBridge();
    private static final Logger LOGGER = LogUtils.getLogger();
    private final SceneMeshStream terrain = new SceneMeshStream();
    private final ClipmapMaterialResolver clipmapMaterials = new ClipmapMaterialResolver();
    private final SceneEffectsStream effects = new SceneEffectsStream();
    private final DynamicSceneStream dynamic = new DynamicSceneStream();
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
    private final BeaconSceneStream beacons = new BeaconSceneStream();
    private final PrecipitationGridStream precipitation = new PrecipitationGridStream();
    private final WaterGridStream waterGrid = new WaterGridStream();
    private final LightningStream lightning = new LightningStream();
    private final RemoteChunkCache remoteCache = new RemoteChunkCache();
    private VoxyClientIngest voxyIngest;
    private final ControlSharedMemory.StateSnapshot shmState = new ControlSharedMemory.StateSnapshot();
    private final ControlSharedMemory.LookSample ueLook = new ControlSharedMemory.LookSample();
    private final ByteBuffer cameraPose = ByteBuffer.allocate(ControlSharedMemory.CAMERA_SAMPLE_BYTES);
    private ClientLevel level;
    private LocalTransport transport;
    private LocalTransport.Connection connection;
    private ControlSharedMemory controlShm;
    private boolean selectionOutlineSupported;
    private BlockStateModelSet modelSource;
    private Object atlasSource;
    private MeshOptions meshOptions;
    private VideoSettings advertisedVideo;
    private FarTerrainSettings advertisedFarTerrain;
    private FarTerrainSettings.ContractRequest advertisedLodRequest;
    private FarTerrainSettings lodRequestSettings;
    private int lodRequestNearOption;
    private FarTerrainSettings.ContractRequest lodRequest;
    private NearRange advertisedNearRange;
    private ChunkPos advertisedNearCenter;
    private long nextNearHeartbeatNs;
    private int advertisedInput = -1;
    private int advertisedFullscreen = -1;
    private boolean advertisedWindow;
    private int sceneSerial;
    // Unlike the global allocator, only describes a World actually queued on this connection.
    private int publishedScene;
    private boolean worldPending;
    private boolean preloadWorld;
    private Path advertisedRemoteSave;
    private boolean sceneBridged;
    private boolean compiledSectionNotified;
    private LocalPlayer pendingRespawn;
    private boolean terrainFailed;
    private boolean sampleEnvironment;
    private EnvironmentState advertisedEnvironment;
    private boolean advertisedEnvironmentExtended;
    private long tickCounter;
    private long lastTickTimeNs;
    private long overrideEpoch;
    private int teleportEpoch;
    private float mainHandEquip = 1.0f;
    private float offHandEquip = 1.0f;
    private boolean lastGameplayLook;
    private boolean hasEyeHeight;
    private float prevEyeHeight;
    private float currEyeHeight;
    private boolean hasEyePose;
    private double lastEyeX;
    private double lastEyeY;
    private double lastEyeZ;
    private float lastVerticalFov = 70.0f;
    private float lastAspectRatio = 16.0f / 9.0f;
    private final VisualEffectsSharedMemory.StateSnapshot vfxState = new VisualEffectsSharedMemory.StateSnapshot();
    private final Quaternionf qDelta = new Quaternionf();
    private boolean hasVfxSnapshot;
    private int vfxFrameTag;
    private int cameraEntityEpoch;
    private Entity lastCameraEntity;
    private boolean forceAuthoritativeLook;
    private int lastViewportGeneration;
    private float currentMenuBlurRadius;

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
        if (!RendererProcess.autostartEnabled() && transport == null) {
            transport = new LocalTransport(null);
        }
    }

    LocalTransport openSession(RendererProcess renderer) {
        transport = new LocalTransport(renderer);
        return transport;
    }

    void pauseWrites() {
        IntegratedChunkPreloader.suspend();
        remoteCache.pause();
    }

    void endSession() {
        suspendExternalLod();
        remoteCache.unbind();
        IntegratedChunkPreloader.suspend();
        remoteCache.suspend();
        transport.close();
        transport = null;
        level = null;
        controlShm = null;
        connection = null;
        sceneBridged = false;
        terrain.reset();
        dynamic.reset();
        beacons.reset();
        DirtyChunkSaves.select(null, 0);
    }

    public void close() {
        suspendExternalLod();
        IntegratedChunkPreloader.suspend();
        remoteCache.close();
        terrain.close();
        dynamic.reset();
        beacons.reset();
        if (transport != null) {
            transport.close(true);
        }
    }

    private void refreshConnection(Minecraft minecraft) {
        if (transport != null && BridgePresentation.legacySingleWindow()) {
            BridgePresentation.updateStartupScreen(minecraft, transport);
        }
        LocalTransport.Connection ready = transport == null ? null : transport.current();
        if (connection != ready) {
            suspendExternalLod();
            remoteCache.unbind();
            pauseWrites();
            connection = ready;
            publishedScene = 0;
            RenderModeController.INSTANCE.connect(ready);
            level = null;
            advertisedInput = -1;
            advertisedFullscreen = -1;
            advertisedWindow = false;
            advertisedVideo = null;
            advertisedFarTerrain = null;
            advertisedLodRequest = null;
            advertisedNearRange = null;
            controlShm = ready == null ? null : ready.controlShm;
            selectionOutlineSupported = controlShm != null && controlShm.supports(ControlSharedMemory.CAP_SELECTION_OUTLINE);
            terrain.reset();
            effects.reset();
            dynamic.reset();
            beacons.reset();
            precipitation.reset();
            waterGrid.reset();
            lightning.reset();
            terrainFailed = false;
            sampleEnvironment = false;
            advertisedEnvironment = null;
            advertisedEnvironmentExtended = false;
            hasEyePose = false;
            hasEyeHeight = false;
            lastGameplayLook = false;
            forceAuthoritativeLook = false;
            lastViewportGeneration = 0;
            currentMenuBlurRadius = 0.0f;
            hasVfxSnapshot = false;
            lastCameraEntity = null;
        }
        if (ready != null && BridgePresentation.canCapture(minecraft) && mayStream(ready)) {
            if (!advertisedWindow) {
                var window = minecraft.getWindow();
                advertisedWindow = ready.sendControl(BridgeWire.frame(BridgeWire.WINDOW, 13)
                        .putInt(window.getX()).putInt(window.getY()).putShort((short) window.getWidth())
                        .putShort((short) window.getHeight()).put((byte) (BridgePresentation.wantsSingleWindow() ? 1 : 0)).flip());
                if (!advertisedWindow) {
                    return;
                }
            }
            VideoSettings video = VideoSettings.read(minecraft);
            if (!video.equals(advertisedVideo) && ready.sendControl(
                    BridgeWire.frame(BridgeWire.VIDEO_SETTINGS, BridgeWire.VIDEO_SETTINGS_BYTES)
                            .put((byte) video.viewDistance()).putShort((short) video.fpsLimit())
                            .put((byte) video.flags()).put((byte) video.filtering()).put((byte) video.anisotropy()).flip())) {
                advertisedVideo = video;
            }
            if (BridgePresentation.wantsSingleWindow()) {
                int fullscreen = McWindow.fullscreen(minecraft.getWindow()) ? 1 : 0;
                if (advertisedFullscreen != fullscreen && ready.sendControl(BridgeWire.frame(BridgeWire.WINDOW_MODE, 1)
                        .put((byte) fullscreen).flip())) {
                    advertisedFullscreen = fullscreen;
                }
            }
            int inputMode = inputConnection() == null ? 0 : RemoteControls.inputMode(minecraft);
            if (advertisedInput != inputMode && ready.sendControl(BridgeWire.frame(BridgeWire.INPUT_AVAILABILITY, 1)
                    .put((byte) inputMode).flip())) {
                advertisedInput = inputMode;
            }
        }
    }

    static final class TerrainPolicy {
        private TerrainPolicy() {}

        static boolean canBridge(int height, boolean sameLevel, boolean terrainFailed) {
            return height > 0 && height <= BridgeWire.MAX_HEIGHT && !(sameLevel && terrainFailed);
        }

        static boolean canWrite(boolean streaming, boolean managed, boolean foreground,
                                boolean currentScene, boolean ready) {
            // Unmanaged replays have no owned desktop window. Keep their existing explicit opt-ins.
            return streaming && (!managed || (foreground && currentScene && ready));
        }
    }

    private boolean rendererSceneReady(LocalTransport.Connection peer) {
        return peer != null && peer == connection && !worldPending && !terrainFailed && level != null
                && publishedScene != 0 && publishedScene == sceneSerial && peer.readyScene == publishedScene;
    }

    private boolean mayStartWrites(boolean streaming, ClientLevel currentLevel) {
        var mode = RenderModeController.INSTANCE;
        return TerrainPolicy.canWrite(streaming, mode.managesWindow(), mode.allowsNewWrites(connection),
                currentLevel != null && level == currentLevel, rendererSceneReady(connection));
    }

    public void tick(Minecraft minecraft) {
        FarTerrainControls.openRequestedScreen(minecraft);
        refreshConnection(minecraft);
        boolean streaming = presentationConnection() != null && (RenderModeController.INSTANCE.managesWindow()
                ? RenderModeController.INSTANCE.streams(connection) : inputConnection() != null);
        var farTerrain = FarTerrainSettings.current();
        ClientLevel currentLevel = minecraft.player != null ? minecraft.level : null;
        boolean mayWrite = mayStartWrites(streaming, currentLevel);
        if (!mayWrite) IntegratedChunkPreloader.suspend();
        // The path may be read for warm-up. Opening the writer and taking new snapshots
        // require a separate grant, including on the column unload path.
        boolean useCache = farTerrain.allowsCache(streaming) && currentLevel != null
                && TerrainPolicy.canBridge(currentLevel.getHeight(), currentLevel == level, terrainFailed);
        remoteCache.tick(minecraft, RemoteChunkCache.Access.forSession(useCache, mayWrite));
        if (!streaming) {
            suspendExternalLod();
            DirtyChunkSaves.select(null, 0);
            remoteCache.unbind();
            IntegratedChunkPreloader.suspend();
            worldPending |= level != null;
            return;
        }
        if (connection.controlShm.supports(ControlSharedMemory.CAP_CLIPMAP_SETTINGS)) {
            FarTerrainSettings settings = farTerrain;
            if (!settings.allowsGeneration()) IntegratedChunkPreloader.suspend();
            // Keep the initial settings ahead of World in the reliable terrain queue.
            if (!settings.equals(advertisedFarTerrain)) {
                if (!connection.sendTerrain(settings.encode())) {
                    return;
                }
                advertisedFarTerrain = settings;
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
        Path remoteSave = currentLevel == null ? null : remoteCache.saveRoot(currentLevel);
        MeshOptions currentOptions = new MeshOptions(minecraft.options.ambientOcclusion().get(),
                McTerrain.cutoutLeaves(minecraft), minecraft.options.biomeBlendRadius().get(),
                BridgeSettings.connectedGlassEnabled(), BridgeSettings.cullInnerLeavesEnabled());
        if (worldPending || restartForRespawn || level != currentLevel || remoteCache.needsWorldRefresh()
                || !Objects.equals(advertisedRemoteSave, remoteSave)
                || (currentLevel != null && (modelSource != currentModels
                || atlasSource != currentTexture || !currentOptions.equals(meshOptions)))) {
            suspendExternalLod();
            pauseWrites();
            level = currentLevel;
            modelSource = currentModels;
            atlasSource = currentTexture;
            meshOptions = currentOptions;
            terrain.reset();
            effects.reset();
            dynamic.reset();
            beacons.reset();
            precipitation.reset();
            waterGrid.reset();
            lightning.reset();
            compiledSectionNotified = false;
            advertisedLodRequest = null;
            advertisedNearRange = null;
            terrainFailed = false;
            sampleEnvironment = false;
            advertisedEnvironment = null;
            advertisedEnvironmentExtended = false;
            hasEyePose = false;
            hasEyeHeight = false;
            lastGameplayLook = false;
            forceAuthoritativeLook = false;
            lastViewportGeneration = 0;
            currentMenuBlurRadius = 0.0f;
            hasVfxSnapshot = false;
            lastCameraEntity = null;
            overrideEpoch++;
            teleportEpoch++;
            connection.changeInputScene(sceneSerial + 1);
            var server = minecraft.getSingleplayerServer();
            var serverLevel = (server != null && level != null) ? server.getLevel(level.dimension()) : null;
            boolean hasSeed = serverLevel != null;
            long worldSeed = hasSeed ? serverLevel.getSeed() : 0L;
            byte[] save = null;
            byte[] dimension = null;
            if (level != null && connection.controlShm.supports(ControlSharedMemory.CAP_WORLD_SAVE)) {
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
            ByteBuffer world = BridgeWire.frame(BridgeWire.WORLD, 21 + metadataBytes).putInt(++sceneSerial)
                    .putInt(level == null ? 0 : McWorld.minY(level)).putInt(level == null ? 0 : level.getHeight())
                    .put((byte) (hasSeed ? 1 : 0)).putLong(worldSeed);
            if (hasSaveInfo) {
                world.putShort((short) save.length).putShort((short) dimension.length).put(save).put(dimension);
            }
            boolean dirtyChunks = hasSaveInfo && save.length > 0
                    && connection.controlShm.supports(ControlSharedMemory.CAP_DIRTY_CHUNKS);
            synchronized (remoteCache) {
                ByteBuffer worldFrame = world.flip();
                boolean accepted = connection.controlShm.supports(ControlSharedMemory.CAP_API_LIGHTS)
                        ? connection.sendTerrain(List.of(worldFrame, BridgeWire.apiLights(sceneSerial, List.of())))
                        : connection.sendTerrain(worldFrame);
                if (!accepted) {
                    worldPending = true;
                    DirtyChunkSaves.select(null, 0);
                    remoteCache.unbind();
                    return;
                }
                remoteCache.bind(dirtyChunks && remoteSave != null);
            }
            worldPending = false;
            publishedScene = sceneSerial;
            advertisedRemoteSave = remoteSave;
            preloadWorld = dirtyChunks && serverLevel != null;
            DirtyChunkSaves.select(dirtyChunks ? serverLevel : null, sceneSerial);
            publishControlState(minecraft, false);
            if (level != null) {
                try {
                    boolean extendedAtlas = connection.controlShm.supports(ControlSharedMemory.CAP_EXTENDED_ATLAS);
                    terrain.start(minecraft, currentLevel, currentAtlas,
                            connection.controlShm.supports(ControlSharedMemory.CAP_STAINED_GLASS),
                            connection.controlShm.supports(ControlSharedMemory.CAP_TERRAIN_EDIT_BATCH),
                            extendedAtlas);
                    dynamic.configure(connection.controlShm, extendedAtlas);
                    var atlasLayout = terrain.blockAtlasLayout();
                    dynamic.trackBlockAtlas(currentAtlas, atlasLayout.mips(), atlasLayout.scaleShift());
                } catch (RuntimeException failure) {
                    fallBackToMinecraft(minecraft, failure);
                }
            }
        }
        publishControlState(minecraft, true);
        if (level == null || terrainFailed || advertisedVideo == null) {
            return;
        }
        updateVoxyIngest(minecraft);
        if (listener != null && connection.controlShm.supports(ControlSharedMemory.CAP_LOD_CONTRACT)
                && !publishLodContract(minecraft, listener, farTerrain)) {
            return;
        }
        var externalLod = updateExternalLod(minecraft, currentTexture, farTerrain);
        if (mayWrite && mayStartWrites(streaming, currentLevel) && farTerrain.allowsGeneration() && preloadWorld
                && connection.controlShm.supports(ControlSharedMemory.CAP_CLIPMAP_SETTINGS)
                && (externalLod == null || !externalLod.pausesBuiltinPrefetch(sceneSerial))) {
            var server = minecraft.getSingleplayerServer();
            IntegratedChunkPreloader.updateRequest(minecraft, server == null ? null : server.getLevel(level.dimension()),
                    advertisedVideo.viewDistance());
        } else {
            IntegratedChunkPreloader.suspend();
        }
        DirtyChunkSaves.publish(connection, sceneSerial);
        remoteCache.publish(connection, sceneSerial);
        sampleEnvironment = true;
        if (!compiledSectionNotified && rendererSceneReady(connection) && listener != null && presentationActive()) {
            // Replace the vanilla compiled-section signal with confirmation from the renderer owning the scene.
            Runnable ready = McView.compiled(listener);
            if (ready != null) {
                ready.run();
                compiledSectionNotified = true;
            }
        }

        try {
            if (!clipmapMaterials.tick(connection, sceneSerial, minecraft, level, modelSource)) return;
            Vec3 eye = minecraft.player.getEyePosition();
            // The UE acknowledgement follows the block atlas and initial terrain meshes in the reliable stream.
            if (connection.readyScene == sceneSerial) {
                effects.tick(connection, sceneSerial, minecraft, level, modelSource, eye);
                waterGrid.tick(connection, sceneSerial, level, minecraft.player.chunkPosition(),
                        advertisedVideo.viewDistance());
                precipitation.tick(connection, sceneSerial, level, minecraft.player.chunkPosition(),
                        advertisedVideo.viewDistance());
                lightning.tick(connection, sceneSerial, level);
                beacons.tick(connection, sceneSerial, level);
            }
            terrain.tick(connection, sceneSerial, SectionPos.of(minecraft.player),
                    eye, advertisedVideo.viewDistance());
        } catch (RuntimeException failure) {
            fallBackToMinecraft(minecraft, failure);
        }
    }

    private FarTerrainSettings.ContractRequest lodRequest(FarTerrainSettings settings, int nearOption) {
        if (lodRequestSettings != settings || lodRequestNearOption != nearOption) {
            lodRequest = settings.contractRequest(nearOption);
            lodRequestSettings = settings;
            lodRequestNearOption = nearOption;
        }
        return lodRequest;
    }

    private boolean publishLodContract(Minecraft minecraft, ClientPacketListener listener, FarTerrainSettings settings) {
        int option = BridgeMath.clamp(minecraft.options.renderDistance().get(), 2, 255);
        var request = lodRequest(settings, option);
        boolean requestChanged = !request.equals(advertisedLodRequest);
        if (requestChanged) {
            if (!connection.sendTerrain(request.encode(sceneSerial))) return false;
            advertisedLodRequest = request;
        }

        // Vanilla applies the server's announced radius on the client thread at login and on radius packets.
        int vanillaEffective = minecraft.options.getEffectiveRenderDistance();
        int effective = advertisedVideo.viewDistance();
        int server = BridgeMath.clamp(listener.serverChunkRadius, 0, 255);
        int reasons = (option < request.nearRd() ? 1 : 0)
                | (server > 0 && server < Math.max(option, request.nearRd()) ? 2 : 0)
                | (vanillaEffective != effective ? 4 : 0)
                | (minecraft.getSingleplayerServer() != null ? 8 : 0);
        NearRange range = new NearRange(effective, option, server, reasons);
        ChunkPos center = minecraft.player.chunkPosition();
        long now = System.nanoTime();
        boolean rangeChanged = !range.equals(advertisedNearRange);
        if (requestChanged || rangeChanged || !center.equals(advertisedNearCenter) || now >= nextNearHeartbeatNs) {
            DebugStats stats = connection.debugStats;
            int maxEdge = 2 * BridgeWire.MAX_VIEW_DISTANCE + 1;
            int synced = stats != null && stats.scene() == sceneSerial
                    ? Math.min(stats.receivedColumns(), maxEdge * maxEdge) : 0;
            if (!connection.sendTerrain(BridgeWire.frame(BridgeWire.LOD_CLIENT_NEAR_STATE, BridgeWire.LOD_CLIENT_NEAR_STATE_BYTES)
                    .putInt(sceneSerial).put((byte) effective).put((byte) option).put((byte) server).put((byte) reasons)
                    .putShort((short) synced).putInt(McWorld.x(center)).putInt(McWorld.z(center)).flip())) return false;
            if (requestChanged || rangeChanged) {
                LOGGER.info("VoxGlint LOD world={} policy={} policySource={} requestedNearRd={} nearSource={} "
                                + "effectiveNearRd={} clientOption={} serverRadius={} reasons=0x{} syncedColumns={} "
                                + "requestedFar={}/{}/{} (client CLI > clipmap JSON > Minecraft option/default)",
                        Integer.toUnsignedString(sceneSerial), request.policy(), request.policySource(), request.nearRd(),
                        request.nearSource(), effective, option, server, Integer.toHexString(reasons), synced,
                        request.radius(), request.density(), request.maxVoxel());
            }
            advertisedNearRange = range;
            advertisedNearCenter = center;
            nextNearHeartbeatNs = now + 1_000_000_000L;
        }
        return true;
    }

    private void fallBackToMinecraft(Minecraft minecraft, RuntimeException failure) {
        LOGGER.error("Minecraft UE terrain export failed, rendering this world in Minecraft", failure);
        suspendExternalLod();
        remoteCache.unbind();
        remoteCache.suspend();
        // The empty World below already revoked its save path. Don't restart this failed
        // scene next tick just because the cache no longer returns a path.
        advertisedRemoteSave = null;
        IntegratedChunkPreloader.suspend();
        terrainFailed = true;
        terrain.reset();
        effects.reset();
        dynamic.reset();
        beacons.reset();
        hasEyePose = false;
        hasEyeHeight = false;
        lastGameplayLook = false;
        forceAuthoritativeLook = false;
        lastViewportGeneration = 0;
        currentMenuBlurRadius = 0.0f;
        hasVfxSnapshot = false;
        lastCameraEntity = null;
        overrideEpoch++;
        connection.changeInputScene(sceneSerial + 1);
        connection.sendTerrain(BridgeWire.frame(BridgeWire.WORLD, 12).putInt(++sceneSerial).putLong(0).flip());
        DirtyChunkSaves.select(null, 0);
        clearVisualEffectsIfConnected();
        publishControlState(minecraft, false);
    }

    public void onServerForcedLook(Minecraft minecraft) {
        teleportEpoch++;
        publishControlState(minecraft, false, true);
    }

    public void onServerPositionSync(Minecraft minecraft) {
        teleportEpoch++;
        publishControlState(minecraft, false, false);
    }

    public void onTeleport(Minecraft minecraft) {
        hasEyeHeight = false;
        teleportEpoch++;
        publishControlState(minecraft, false, true);
    }

    public void onServerRespawn(Minecraft minecraft) {
        onTeleport(minecraft);
        // An in-dimension respawn replaces the player and starts a new load on the same ClientLevel.
        pendingRespawn = level != null && level == minecraft.level && !terrainFailed ? minecraft.player : null;
    }

    public void syncControlState(Minecraft minecraft) {
        publishControlState(minecraft, false, false);
    }

    public void requestLookSync(Minecraft minecraft) {
        publishControlState(minecraft, false, true);
    }

    public void updateHandEquip(float mainHeight, float offHeight) {
        mainHandEquip = mainHeight;
        offHandEquip = offHeight;
    }

    boolean canUseZeroLatencyLook(Minecraft minecraft) {
        if (controlShm == null || level == null || terrainFailed || forceAuthoritativeLook) {
            return false;
        }
        LocalPlayer player = minecraft.player;
        boolean cameraDetached = minecraft.gameRenderer != null && McView.main(minecraft.gameRenderer).isDetached();
        return RemoteControls.acceptsGameplayInput(minecraft)
                && player != null
                && !cameraDetached
                && minecraft.options.getCameraType().isFirstPerson()
                && !minecraft.options.smoothCamera
                && player.getVehicle() == null
                && !player.isSleeping()
                && minecraft.getCameraEntity() == player;
    }

    boolean applyZeroLatencyLook(Minecraft minecraft, int activeCapture, LocalTransport.Connection peer) {
        if (activeCapture == 0 || !canUseZeroLatencyLook(minecraft)) {
            return false;
        }
        if (!controlShm.readUeLook(ueLook)) {
            return false;
        }
        if (!ueLook.active() || ueLook.worldSerial != sceneSerial || ueLook.captureId != activeCapture
                || ueLook.ackOverrideEpoch != overrideEpoch
                || !Float.isFinite(ueLook.yaw) || !Float.isFinite(ueLook.pitch)) {
            return false;
        }
        float clampedPitch = BridgeMath.clamp(ueLook.pitch, -90.0f, 90.0f);
        LocalPlayer player = minecraft.player;
        boolean changed = player.getYRot() != ueLook.yaw || player.getXRot() != clampedPitch;
        player.setYRot(ueLook.yaw);
        player.setXRot(clampedPitch);
        player.yRotO = ueLook.yaw;
        player.xRotO = clampedPitch;
        if (changed) {
            McClient.idleLimit().ifPresent(limit -> limit.input(minecraft));
        }
        if (ueLook.lookSerial != 0) {
            peer.recordAppliedLook(activeCapture, ueLook.lookSerial);
        }
        return true;
    }

    private void publishControlState(Minecraft minecraft, boolean advanceTick) {
        publishControlState(minecraft, advanceTick, false);
    }

    private void publishControlState(Minecraft minecraft, boolean advanceTick, boolean bumpOverride) {
        if (controlShm == null) {
            return;
        }
        LocalPlayer player = minecraft.player;
        boolean inWorld = level != null && player != null && !terrainFailed;
        boolean paused = minecraft.isPaused();
        if (advanceTick && inWorld && !paused) {
            tickCounter++;
            lastTickTimeNs = System.nanoTime();
        }
        boolean gameplayLook = canUseZeroLatencyLook(minecraft);
        if (bumpOverride || (gameplayLook && !lastGameplayLook)) {
            overrideEpoch++;
        }
        lastGameplayLook = gameplayLook;

        int flags = 0;
        if (inWorld) {
            flags |= ControlSharedMemory.FLAG_IN_WORLD;
        }
        if (gameplayLook) {
            flags |= ControlSharedMemory.FLAG_GAMEPLAY_LOOK;
        }
        if (McClient.screen(minecraft) != null || McClient.overlay(minecraft) != null) {
            flags |= ControlSharedMemory.FLAG_GUI_OPEN;
        }
        if (paused) {
            flags |= ControlSharedMemory.FLAG_IS_PAUSED;
        }
        flags |= McClient.inversionFlags(minecraft);
        if (hasEyePose && inWorld) {
            flags |= ControlSharedMemory.FLAG_HAS_EYE_POSE;
        }

        double d = minecraft.options.sensitivity().get() * 0.6000000238418579 + 0.20000000298023224;
        double e = d * d * d;
        double mouseFactor = (player != null && minecraft.options.getCameraType().isFirstPerson() && player.isScoping())
                ? e : e * 8.0;

        ControlSharedMemory.StateSnapshot s = shmState;
        s.worldSerial = sceneSerial;
        s.tickId = tickCounter;
        s.tickTimeNs = lastTickTimeNs;
        s.overrideEpoch = overrideEpoch;
        s.teleportEpoch = teleportEpoch;
        s.mouseFactor = mouseFactor;
        s.verticalFov = lastVerticalFov;
        s.aspectRatio = lastAspectRatio;
        s.eyeX = lastEyeX;
        s.eyeY = lastEyeY;
        s.eyeZ = lastEyeZ;
        s.hitBlockX = 0;
        s.hitBlockY = 0;
        s.hitBlockZ = 0;
        s.hitFace = 0;
        VoxelShape selectionOutline = null;

        if (player != null && inWorld) {
            if (player.isShiftKeyDown()) {
                flags |= ControlSharedMemory.FLAG_SNEAKING;
            }
            if (player.isSprinting()) {
                flags |= ControlSharedMemory.FLAG_SPRINTING;
            }
            if (player.isSwimming()) {
                flags |= ControlSharedMemory.FLAG_SWIMMING;
            }
            if (player.isUsingItem()) {
                flags |= ControlSharedMemory.FLAG_USING_ITEM;
            }
            s.prevX = player.xo;
            s.prevY = player.yo;
            s.prevZ = player.zo;
            s.currX = player.getX();
            s.currY = player.getY();
            s.currZ = player.getZ();
            float eyeH = player.getEyeHeight();
            if (!hasEyeHeight) {
                prevEyeHeight = currEyeHeight = eyeH;
                hasEyeHeight = true;
            } else if (advanceTick && !paused) {
                prevEyeHeight = currEyeHeight;
                currEyeHeight += (eyeH - currEyeHeight) * 0.5f;
            }
            s.prevEyeHeight = prevEyeHeight;
            s.currEyeHeight = currEyeHeight;
            s.forcedYaw = player.getYRot();
            s.forcedPitch = player.getXRot();
            s.mainHandSwing = McScene.swing(player);
            s.mainHandEquip = mainHandEquip;
            s.offHandSwing = 0.0f;
            s.offHandEquip = offHandEquip;
            s.useAction = player.isUsingItem() ? (byte) player.getUseItem().getUseAnimation().ordinal() : 0;
            s.useProgress = player.isUsingItem() ? player.getTicksUsingItem() / 20.0f : 0.0f;
            s.mainHandModelHash = computeItemModelHash(player.getItemInHand(InteractionHand.MAIN_HAND));
            s.offHandModelHash = computeItemModelHash(player.getItemInHand(InteractionHand.OFF_HAND));

            if (!McView.hidden(minecraft) && minecraft.hitResult instanceof BlockHitResult bhr
                    && bhr.getType() == HitResult.Type.BLOCK) {
                BlockPos hitPos = bhr.getBlockPos();
                flags |= ControlSharedMemory.FLAG_HAS_BLOCK_HIT;
                s.hitBlockX = hitPos.getX();
                s.hitBlockY = hitPos.getY();
                s.hitBlockZ = hitPos.getZ();
                s.hitFace = (byte) bhr.getDirection().ordinal();
                if (selectionOutlineSupported && (flags & ControlSharedMemory.FLAG_GUI_OPEN) == 0) {
                    var cameraEntity = minecraft.getCameraEntity();
                    var context = cameraEntity == null ? CollisionContext.empty() : CollisionContext.of(cameraEntity);
                    selectionOutline = level.getBlockState(hitPos).getShape(level, hitPos, context);
                }
            }
        } else {
            hasEyeHeight = false;
            s.prevX = s.prevY = s.prevZ = 0.0;
            s.currX = s.currY = s.currZ = 0.0;
            s.prevEyeHeight = s.currEyeHeight = 0.0f;
            s.forcedYaw = s.forcedPitch = 0.0f;
            s.mainHandSwing = s.offHandSwing = s.useProgress = 0.0f;
            s.useAction = 0;
            s.mainHandModelHash = s.offHandModelHash = 0L;
        }
        s.flags = flags;
        controlShm.publishState(s, selectionOutline);
    }

    private static long computeItemModelHash(ItemStack stack) {
        if (stack.isEmpty()) {
            return 0L;
        }
        String key = BuiltInRegistries.ITEM.getKey(stack.getItem()).toString();
        long h = 0xcbf29ce484222325L;
        for (int i = 0; i < key.length(); i++) {
            h ^= key.charAt(i);
            h *= 0x100000001b3L;
        }
        return h;
    }

    LocalTransport.Connection inputConnection() {
        RenderModeController mode = RenderModeController.INSTANCE;
        if ((mode.managesWindow() && !mode.acceptsRemoteInput(connection))
                || (BridgePresentation.wantsSingleWindow() && !BridgePresentation.isHidden())) {
            return null;
        }
        return presentationConnection();
    }

    private boolean presentationActive() {
        // Loading a world must also complete while an already acquired window is in the background.
        var mode = RenderModeController.INSTANCE;
        return mode.managesWindow() ? mode.active() && presentationConnection() != null : inputConnection() != null;
    }

    private boolean mayStream(LocalTransport.Connection peer) {
        return !RenderModeController.INSTANCE.managesWindow() || RenderModeController.INSTANCE.streams(peer);
    }

    void deliverFileDrops(Minecraft minecraft, LocalTransport.Connection peer) {
        LocalTransport.DroppedFiles drop;
        while ((drop = peer.fileDrops.poll()) != null) {
            if (drop.scene() == sceneSerial && McClient.overlay(minecraft) == null && McClient.screen(minecraft) != null) {
                McClient.screen(minecraft).onFilesDrop(drop.paths());
            }
        }
    }

    private LocalTransport.Connection presentationConnection() {
        return connection != null && transport != null && connection.viewport.packedSize() != 0
                && transport.current() == connection ? connection : null;
    }

    public boolean suppressInactiveWindowPause(Minecraft minecraft) {
        // Vanilla updates the pause flag after rendering. Closing the menu must suppress the focus check immediately.
        return presentationActive() && RemoteControls.gameplayScreen(minecraft);
    }

    public void beginClientFrame(Minecraft minecraft) {
        long now = System.nanoTime();
        if (frameStarted != 0) {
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
                : transport != null && transport.takeCloseRequest() != null && BridgePresentation.isHidden();
        if (closeRequested) {
            minecraft.stop();
            return;
        }
        boolean ready = !worldPending && (minecraft.level == null ? level == null
                : minecraft.player != null && level == minecraft.level && rendererSceneReady(peer));
        if (ready && minecraft.level != null && (mode.managesWindow() ? mode.streams(peer) : inputConnection() != null)) {
            try {
                terrain.publishReadyEdit(peer, sceneSerial, minecraft.level);
            } catch (RuntimeException failure) {
                fallBackToMinecraft(minecraft, failure);
                ready = false;
            }
        }
        mode.update(minecraft, peer, publishedScene, ready);
        if (mode.managesWindow() && !mayStartWrites(mode.streams(peer), minecraft.player == null ? null : minecraft.level)) {
            // Focus, world and session changes can precede the next game tick.
            pauseWrites();
        }
        if (perfRequest != null) {
            BridgeLatencyCapture.frameContext(connection, sceneSerial, mode.managesWindow() && mode.acceptsRemoteInput(peer));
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
                && TerrainPolicy.canBridge(minecraft.level.getHeight(), minecraft.level == level, terrainFailed);
        var externalLod = peer == null ? null : peer.externalLod();
        boolean externallyOwned = sceneBridged && level == minecraft.level && externalLod != null
                && peer.readyScene == sceneSerial && externalLod.ownsScene(sceneSerial);
        if (externallyOwned != ExternalLodHooks.renderOwned()) ExternalLodHooks.nativeOwnership(externallyOwned);
        if (InspectProbe.INSTANCE.pending()) {
            var atlas = terrain.blockAtlasLayout();
            var probe = InspectProbe.INSTANCE;
            probe.begin(minecraft, sceneBridged, sceneSerial, rendererSceneReady(connection), atlas == null ? null : atlas.scaleShift());
            if (probe.blockPosition() != null && sceneBridged && level == minecraft.level) {
                NearRange range = advertisedNearRange;
                probe.event("terrain-section", "state", terrain.sectionStatus(SectionPos.of(probe.blockPosition())),
                        "clipmapSettings", advertisedFarTerrain != null, "nearRange", range == null ? null : JsonWriter.object(
                                "effective", range.effective, "option", range.option, "server", range.server, "reasons", range.reasons));
            }
        }
        return sceneBridged;
    }

    private static long elapsed(long start, long end) {
        return start == 0 || end < start ? -1 : end - start;
    }

    public boolean isSceneBridged() { return sceneBridged; }

    private ExternalLodStream updateExternalLod(Minecraft minecraft, Object currentTexture, FarTerrainSettings settings) {
        var stream = connection.externalLod();
        if (stream == null && connection.controlShm.supports(ControlSharedMemory.CAP_EXTERNAL_LOD_SHM)
                && ExternalLodStream.wantsStream(settings)) {
            stream = connection.startExternalLod();
        }
        if (stream != null) {
            var cameraEntity = minecraft.getCameraEntity();
            int option = BridgeMath.clamp(minecraft.options.renderDistance().get(), 2, 255);
            stream.update(level, sceneSerial, (cameraEntity != null ? cameraEntity : minecraft.player).blockPosition(),
                    advertisedVideo.viewDistance(), settings, System.identityHashCode(currentTexture),
                    lodRequest(settings, option).strictMaxVoxel());
        }
        return stream;
    }

    private void suspendExternalLod() {
        if (voxyIngest != null) voxyIngest.clear();
        if (connection != null) {
            var stream = connection.externalLod();
            if (stream != null) stream.suspend();
        }
        if (ExternalLodHooks.renderOwned()) ExternalLodHooks.nativeOwnership(false);
    }

    private void updateVoxyIngest(Minecraft minecraft) {
        if (!sceneBridged || minecraft.level != level || !ExternalLodHooks.voxyIngestHooked()) {
            if (voxyIngest != null) voxyIngest.clear();
            return;
        }
        if (voxyIngest == null) voxyIngest = new VoxyClientIngest();
        var cameraEntity = minecraft.getCameraEntity();
        voxyIngest.tick(level, SectionPos.of(cameraEntity != null ? cameraEntity : minecraft.player), sceneSerial);
    }

    ExternalLodStream.Status externalLodStatus() {
        var stream = connection == null ? null : connection.externalLod();
        return stream == null ? ExternalLodStream.Status.EMPTY : stream.snapshot();
    }

    public boolean supportsVisualEffectsShm() {
        return controlShm != null && controlShm.supports(ControlSharedMemory.CAP_VISUAL_EFFECTS_SHM);
    }

    public boolean supportsCameraBobRigid() {
        return controlShm != null && controlShm.supports(ControlSharedMemory.CAP_CAMERA_BOB_RIGID);
    }

    public boolean supportsScreenEffects() {
        return controlShm != null && controlShm.supports(ControlSharedMemory.CAP_SCREEN_EFFECTS_V1);
    }

    /** Returns -1 for a hidden counter and 0 while its FPS sample is unavailable. */
    public float outputFps() {
        return controlShm != null && debugStats() != null ? controlShm.readOutputFps(sceneSerial) : -1;
    }

    public void atlasAnimated(TextureAtlas atlas) {
        dynamic.atlasAnimated(atlas);
    }

    public void captureDynamic(Minecraft minecraft, Camera camera, GameRenderState renderState, McFrameTime delta,
                               Consumer<PoseStack> handEffects, boolean forceAuthoritative) {
        String result = "bridge-scene-unavailable";
        try {
            if (sceneBridged && !terrainFailed && connection != null && level != null && minecraft.level == level
                    && minecraft.player != null && connection.readyScene == sceneSerial) {
                result = "capture-error";
                dynamic.capture(connection, sceneSerial, minecraft, level, camera, renderState, delta,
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
        currentMenuBlurRadius = 0.0f;
    }

    public void clearVisualEffectsIfConnected() {
        if (!sceneBridged && extractionStarted != 0 && renderStarted == 0) {
            dynamicStarted = renderStarted = System.nanoTime();
            if (InspectProbe.INSTANCE.inFrame()) VoxGlintCommands.finishInspect(Minecraft.getInstance(), "native-frame");
        }
        forceAuthoritativeLook = false;
        hasVfxSnapshot = false;
        if (connection == null) {
            return;
        }
        VisualEffectsSharedMemory shm = connection.visualEffectsShm();
        if (shm == null) {
            return;
        }
        vfxState.reset();
        vfxState.worldSerial = sceneBridged ? sceneSerial : 0;
        vfxState.frameTag = ++vfxFrameTag;
        vfxState.cameraEntityEpoch = cameraEntityEpoch;
        vfxState.viewportGeneration = lastViewportGeneration;
        shm.publishState(vfxState);
    }

    public void updateMenuBlurAndRepublish(float blurRadius) {
        float clamped = Float.isFinite(blurRadius) ? BridgeMath.clamp(blurRadius, 0.0f, 10.0f) : 0.0f;
        currentMenuBlurRadius = clamped;
        if (!supportsVisualEffectsShm() || connection == null || !hasVfxSnapshot) {
            return;
        }
        VisualEffectsSharedMemory shm = connection.visualEffectsShm();
        if (shm == null || vfxState.menuBlurRadius == clamped) {
            return;
        }
        vfxState.frameTag = ++vfxFrameTag;
        vfxState.menuBlurRadius = clamped;
        shm.publishState(vfxState);
    }

    public boolean publishVisualEffects(Minecraft client, GameRenderer renderer, GameRenderState renderState,
                                        McFrameTime delta,
                                        boolean bobValid, Vector3f bobTrans, Quaternionf bobRot, float bobScaleX) {
        dynamicStarted = System.nanoTime();
        if (!sceneBridged || terrainFailed || connection == null || level == null || client.level != level
                || client.player == null || connection.readyScene != sceneSerial) {
            clearVisualEffectsIfConnected();
            return false;
        }

        LocalPlayer player = client.player;
        Camera camera = McView.main(renderer);
        var cameraState = McView.camera(renderState);
        float cameraPartialTick = delta.camera();
        float partialTick = delta.world();

        boolean camInitialized = camera.isInitialized();
        Entity camEntity = camInitialized ? McView.entity(camera) : null;
        if (camEntity != lastCameraEntity) {
            lastCameraEntity = camEntity;
            cameraEntityEpoch++;
        }

        float viewYaw = player.getViewYRot(cameraPartialTick);
        float viewPitch = player.getViewXRot(cameraPartialTick);
        boolean detached = !camInitialized || camera.isDetached();
        boolean sameEntity = camInitialized && camEntity == player;
        float yawDeltaDeg = sameEntity ? Mth.degreesDifference(viewYaw, McView.yaw(camera)) : 0.0f;
        float pitchDeltaDeg = sameEntity ? Mth.degreesDifference(viewPitch, McView.pitch(camera)) : 0.0f;
        boolean sleeping = McView.sleeping(cameraState) || player.isSleeping();
        boolean forceAuth = detached
                || camEntity != player
                || sleeping
                || client.options.smoothCamera
                || !Float.isFinite(yawDeltaDeg) || !Float.isFinite(pitchDeltaDeg)
                || Math.abs(yawDeltaDeg) > 5.0f
                || Math.abs(pitchDeltaDeg) > 5.0f;
        this.forceAuthoritativeLook = forceAuth;

        if (!supportsVisualEffectsShm()) {
            return forceAuth;
        }
        VisualEffectsSharedMemory shm = connection.ensureVisualEffectsShm();
        if (shm == null) {
            return forceAuth;
        }

        VisualEffectsSharedMemory.StateSnapshot s = vfxState;
        s.reset();
        s.worldSerial = sceneSerial;
        s.frameTag = ++vfxFrameTag;
        s.cameraEntityEpoch = cameraEntityEpoch;
        s.viewportGeneration = lastViewportGeneration;

        int flags = 0;
        if (forceAuth) {
            flags |= VisualEffectsSharedMemory.FLAG_FORCE_AUTHORITATIVE;
        }
        boolean firstPerson = McView.firstPerson(renderState);
        boolean hudHidden = McView.hidden(renderState);
        boolean spectator = client.gameMode != null
                ? client.gameMode.getPlayerMode() == GameType.SPECTATOR
                : player.isSpectator();
        boolean scoping = firstPerson && player.isScoping();
        boolean handsVisible = firstPerson && !cameraState.isPanoramicMode && !sleeping
                && !hudHidden && !spectator && !scoping;
        if (handsVisible) {
            flags |= VisualEffectsSharedMemory.FLAG_HANDS_VISIBLE;
        }
        if (scoping) {
            flags |= VisualEffectsSharedMemory.FLAG_SCOPING;
        }
        if (client.isPaused()) {
            flags |= VisualEffectsSharedMemory.FLAG_IS_PAUSED;
        }
        if (supportsScreenEffects()) {
            flags |= VisualEffectsSharedMemory.FLAG_HUD_VIGNETTE_SUPPRESSED;
        }
        if (firstPerson && !hudHidden
                && McView.debugCrosshair(client)) {
            flags |= VisualEffectsSharedMemory.FLAG_RENDER_3D_CROSSHAIR;
        }
        if (isItemActivationActive(renderer, hudHidden)) {
            flags |= VisualEffectsSharedMemory.FLAG_ITEM_ACTIVATION_ACTIVE;
        }

        double sens = client.options.sensitivity().get() * 0.6000000238418579 + 0.20000000298023224;
        double sensCubed = sens * sens * sens;
        double mouseFactor = scoping ? sensCubed : sensCubed * 8.0;
        s.effectiveMouseFactor = Double.isFinite(mouseFactor) && mouseFactor > 0.0 ? mouseFactor : 0.0;

        boolean sameFirstPerson = sameEntity && !detached;
        double horizCamOffsetSq = 0.0;
        if (sameFirstPerson) {
            Vec3 camPos = McView.eye(camera);
            double baseEyeX;
            double baseEyeY;
            double baseEyeZ;
            if (hasEyeHeight) {
                baseEyeX = Mth.lerp(cameraPartialTick, player.xo, player.getX());
                baseEyeY = Mth.lerp(cameraPartialTick, player.yo, player.getY())
                        + Mth.lerp(cameraPartialTick, prevEyeHeight, currEyeHeight);
                baseEyeZ = Mth.lerp(cameraPartialTick, player.zo, player.getZ());
            } else {
                Vec3 eyePos = player.getEyePosition(cameraPartialTick);
                baseEyeX = eyePos.x;
                baseEyeY = eyePos.y;
                baseEyeZ = eyePos.z;
            }
            double dx = camPos.x - baseEyeX;
            double dy = camPos.y - baseEyeY;
            double dz = camPos.z - baseEyeZ;
            horizCamOffsetSq = dx * dx + dz * dz;
            double camOffsetSq = horizCamOffsetSq + dy * dy;
            FramePublisher.cameraRotationDelta(camera, viewYaw, viewPitch, qDelta);
            if (Double.isFinite(camOffsetSq)
                    && Float.isFinite(qDelta.x) && Float.isFinite(qDelta.y)
                    && Float.isFinite(qDelta.z) && Float.isFinite(qDelta.w)) {
                flags |= VisualEffectsSharedMemory.FLAG_CAM_DELTA_VALID;
                s.camPosDeltaX = dx;
                s.camPosDeltaY = dy;
                s.camPosDeltaZ = dz;
                s.camRotDeltaQx = qDelta.x;
                s.camRotDeltaQy = qDelta.y;
                s.camRotDeltaQz = qDelta.z;
                s.camRotDeltaQw = qDelta.w;
            }
        }
        if (sameFirstPerson && firstPerson && !sleeping && horizCamOffsetSq > 0.04) {
            flags |= VisualEffectsSharedMemory.FLAG_SHOW_LOCAL_PLAYER_FP;
        }

        if (bobValid && supportsCameraBobRigid()
                && Float.isFinite(bobTrans.x) && Float.isFinite(bobTrans.y) && Float.isFinite(bobTrans.z)
                && Float.isFinite(bobRot.x) && Float.isFinite(bobRot.y)
                && Float.isFinite(bobRot.z) && Float.isFinite(bobRot.w)
                && Float.isFinite(bobScaleX) && bobScaleX != 0.0f) {
            flags |= VisualEffectsSharedMemory.FLAG_BOB_VALID;
            s.bobTransX = bobTrans.x;
            s.bobTransY = bobTrans.y;
            s.bobTransZ = bobTrans.z;
            s.bobRotQx = bobRot.x;
            s.bobRotQy = bobRot.y;
            s.bobRotQz = bobRot.z;
            s.bobRotQw = bobRot.w;
            s.bobScaleX = bobScaleX;
        }

        s.handVerticalFov = Float.isFinite(cameraState.hudFov) && cameraState.hudFov > 0.0f
                ? cameraState.hudFov : lastVerticalFov;

        s.vignetteDarkness = McView.vignette(client);
        Entity borderEntity = camEntity != null ? camEntity : client.getCameraEntity();
        s.worldBorderWarning = computeWorldBorderWarning(level, borderEntity);

        float portal = McView.portal(player, partialTick);
        s.portalIntensity = Float.isFinite(portal) ? BridgeMath.clamp(portal, 0.0f, 1.0f) : 0.0f;
        float nausea = McView.nausea(player, partialTick);
        s.nauseaIntensity = Float.isFinite(nausea) ? BridgeMath.clamp(nausea, 0.0f, 1.0f) : 0.0f;
        s.screenEffectScale = BridgeMath.clamp(McView.effectScale(renderState), 0.0f, 1.0f);
        float phaseRad = McScene.spinningAngle(renderer, partialTick) * Mth.DEG_TO_RAD;
        s.spinningPhaseRad = Float.isFinite(phaseRad) ? phaseRad : 0.0f;
        float blur = McView.blur(renderState);
        if (blur >= 0) currentMenuBlurRadius = blur;
        s.menuBlurRadius = BridgeMath.clamp(currentMenuBlurRadius, 0.0f, 10.0f);
        s.hurtFlash = McView.hurt(cameraState);

        if (firstPerson && !sleeping) {
            if (!spectator && player.isOnFire()) {
                flags |= VisualEffectsSharedMemory.FLAG_ON_FIRE;
                s.fireOpacity = 0.9f;
                TextureAtlasSprite fireSprite = McView.fire(client);
                if (fireSprite != null && TextureAtlas.LOCATION_BLOCKS.equals(fireSprite.atlasLocation())) {
                    s.fireU0 = fireSprite.getU0();
                    s.fireV0 = fireSprite.getV0();
                    s.fireU1 = fireSprite.getU1();
                    s.fireV1 = fireSprite.getV1();
                }
            }
            BlockState blocking = McScene.blocking(player, camera);
            if (blocking != null) {
                TextureAtlasSprite suffSprite = McQuads.particle(McQuads.model(McTerrain.models(client), blocking));
                if (suffSprite != null && TextureAtlas.LOCATION_BLOCKS.equals(suffSprite.atlasLocation())) {
                    flags |= VisualEffectsSharedMemory.FLAG_SUFFOCATING;
                    s.suffocateU0 = suffSprite.getU0();
                    s.suffocateV0 = suffSprite.getV0();
                    s.suffocateU1 = suffSprite.getU1();
                    s.suffocateV1 = suffSprite.getV1();
                }
            }
        }

        if (camEntity instanceof LivingEntity living) {
            s.nightVisionFrame = EnvironmentState.nightVisionStrength(living, partialTick);
            s.blindnessFrame = EnvironmentState.blindnessStrength(living, partialTick);
            s.darknessFrame = EnvironmentState.darknessStrength(client, living, partialTick);
        } else {
            s.nightVisionFrame = 0.0f;
            s.blindnessFrame = 0.0f;
            s.darknessFrame = 0.0f;
        }
        s.bossFogFrame = EnvironmentState.bossFogStrength(client, partialTick);

        if (isCustomFluidFog(camera, cameraState)) {
            flags |= VisualEffectsSharedMemory.FLAG_CUSTOM_FLUID_FOG;
        }
        s.postFilterId = resolvePostFilterId(McScene.effectActive(renderer), McScene.postEffect(renderer));
        s.flags = flags;
        hasVfxSnapshot = true;
        shm.publishState(s);
        return forceAuth;
    }

    private static boolean isItemActivationActive(GameRenderer renderer, boolean hudHidden) {
        if (hudHidden) {
            return false;
        }
        return McScene.activating(renderer);
    }

    private static float computeWorldBorderWarning(ClientLevel level, Entity entity) {
        if (entity == null) {
            return 0.0f;
        }
        WorldBorder border = level.getWorldBorder();
        float dist = (float) border.getDistanceToBorder(entity);
        if (!Float.isFinite(dist)) {
            return 0.0f;
        }
        double shrinkingWarning = Math.min(border.getLerpSpeed() * border.getWarningTime(),
                Math.abs(border.getLerpTarget() - border.getSize()));
        double warningDist = Math.max(border.getWarningBlocks(), shrinkingWarning);
        if (dist >= warningDist) {
            return 0.0f;
        }
        return warningDist <= 0.0 ? 1.0f : BridgeMath.clamp(1.0f - (float) (dist / warningDist), 0.0f, 1.0f);
    }

    private boolean isCustomFluidFog(Camera camera, CameraRenderState cameraState) {
        FogType fogType = cameraState.fogType;
        if (!McView.air(fogType)
                && fogType != FogType.WATER && fogType != FogType.LAVA && fogType != FogType.POWDER_SNOW) {
            return true;
        }
        if (!camera.isInitialized() || (!McView.air(fogType))) {
            return false;
        }
        BlockPos camBlock = McView.block(camera);
        var fluid = level.getFluidState(camBlock);
        return !fluid.isEmpty() && !fluid.is(FluidTags.WATER) && !fluid.is(FluidTags.LAVA)
                && McView.eye(camera).y < camBlock.getY() + WaterCapture.height(level, camBlock, fluid);
    }

    private static int resolvePostFilterId(boolean effectActive, Identifier postEffectId) {
        if (!effectActive || postEffectId == null) {
            return VisualEffectsSharedMemory.POST_FILTER_NONE;
        }
        if ("minecraft".equals(postEffectId.getNamespace())) {
            return switch (postEffectId.getPath()) {
                case "creeper" -> VisualEffectsSharedMemory.POST_FILTER_CREEPER;
                case "spider" -> VisualEffectsSharedMemory.POST_FILTER_SPIDER;
                case "invert" -> VisualEffectsSharedMemory.POST_FILTER_INVERT;
                default -> VisualEffectsSharedMemory.POST_FILTER_CUSTOM_UNSUPPORTED;
            };
        }
        return VisualEffectsSharedMemory.POST_FILTER_CUSTOM_UNSUPPORTED;
    }

    public List<dev.minecraftue.bridge.translator.TranslatorDiagnosticsSnapshot> translatorDiagnostics() {
        return dynamic.translatorDiagnostics();
    }

    public boolean retryTranslator(String id) {
        return dynamic.retryTranslator(id);
    }

    public CompletableFuture<Long> clearFarCache() {
        return remoteCache.clearCurrentCache();
    }

    public MotionSmoothnessProbe.Summary diagnosticsMotion(long start, long end) {
        return motion.summarize(start, end);
    }

    public Map<String, Object> diagnosticsTranslators() {
        return JsonWriter.object("translators", translatorDiagnostics(), "claims", dynamic.claimStats(),
                "captureOutcomes", dynamic.translatorOutcomes(),
                "claimsByTranslator", dynamic.translatorClaims());
    }

    public StatusSnapshot diagnosticsStatus(long start, long end) {
        long capabilities = controlShm == null ? 0 : controlShm.peerCapabilities();
        var atlas = terrain.blockAtlasLayout();
        var cache = remoteCache.stats();
        var preload = IntegratedChunkPreloader.stats(Minecraft.getInstance().getSingleplayerServer());
        var translators = translatorDiagnostics();
        var presentation = RenderModeController.INSTANCE;
        var lodStatus = externalLodStatus();
        var status = JsonWriter.object("protocol", BridgeWire.VERSION, "capabilitiesHex", "0x" + Long.toHexString(capabilities),
                "presentation", presentation.diagnostic(),
                "compatibility", BridgeCompatibility.snapshot(connection, lodStatus, presentation.active()),
                "capabilities", capabilities, "perfCaptureControl", (capabilities & ControlSharedMemory.CAP_PERF_CAPTURE_CONTROL) != 0,
                "connected", connection != null, "scene", sceneSerial, "sceneReady", rendererSceneReady(connection),
                "compiledSectionNotified", compiledSectionNotified, "sceneBridged", sceneBridged,
                "hud", UiCapture.INSTANCE.diagnosticPath(), "atlasScaleShift", atlas == null ? null : atlas.scaleShift(),
                "rendererFps", outputFps(), "dynamic", dynamic.diagnostics(),
                "externalLod", lodStatus.asMap(),
                "voxyIngest", voxyIngest == null ? JsonWriter.object("active", false) : voxyIngest.diagnostics(),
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
                        "errors", translators.stream().mapToLong(t -> t.totalErrors()).sum(), "claims", dynamic.claimStats()));
        return new StatusSnapshot(status, motion.summarize(start, end));
    }

    public CompletableFuture<Map<String, Object>> beginPerfCapture(int seconds, long localEnd) {
        LocalTransport.Connection peer = connection;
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
            BridgeLatencyCapture.start(peer, requestId, sceneSerial);
            terrain.timeEdits(perfId);
            future.whenComplete((result, failure) -> {
                if (peer.timingRequest == requestId) {
                    peer.timingRequest = 0;
                    terrain.timeEdits(0);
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
        if (connection != null) {
            BridgeWire.PerfCaptureResult result;
            while ((result = connection.pollPerfCaptureResult()) != null) {
                if (perfRequest != null && perfRequest.peer == connection && perfRequest.id == result.requestId()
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
        boolean connected = request.peer == connection;
        if (connected && perfFinishDeadline == 0 && now - request.localEnd >= 0) {
            connected = connection.sendControl(BridgeWire.perfCaptureControl(request.id, 2, 2, 0));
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
            if (connected) connection.sendControl(BridgeWire.perfCaptureControl(request.id, 2, 0, 0));
            BridgeLatencyCapture.finish(request.peer, request.id);
            request.result.complete(JsonWriter.object("state", connected ? "timeout" : "disconnected",
                    "requestId", Integer.toUnsignedLong(request.id), "targetFrames", PERF_FRAME_CAP,
                    "requestedSeconds", request.requestedSeconds, "frameCapReached", false));
        }
    }

    public DebugStats debugStats() {
        if (!sceneBridged || connection == null) {
            return null;
        }
        DebugStats stats = connection.debugStats;
        return stats != null && stats.scene() == sceneSerial && System.nanoTime() - stats.receivedAt() < 1_000_000_000L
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
        remoteCache.changed(changedLevel, SectionPos.of(pos).chunk());
        terrain.blockChanged(changedLevel, pos);
        if (voxyIngest != null) voxyIngest.sectionChanged(changedLevel, SectionPos.asLong(pos));
        if (level == changedLevel) {
            precipitation.blockChanged(pos);
            waterGrid.blockChanged(pos);
        }
    }

    public void lightChanged(ClientLevel changedLevel, SectionPos section) {
        remoteCache.changed(changedLevel, section.chunk());
        terrain.lightChanged(changedLevel, section);
        if (voxyIngest != null) voxyIngest.sectionChanged(changedLevel, section.asLong());
    }

    public void chunkReplaced(LevelChunk chunk) {
        remoteCache.changed(chunk);
        terrain.chunkReplaced(chunk);
        if (voxyIngest != null && chunk.getLevel() instanceof ClientLevel clientLevel) {
            voxyIngest.chunkChanged(clientLevel, chunk.getPos());
        }
        if (level == chunk.getLevel()) {
            precipitation.chunkReplaced(chunk.getPos());
            waterGrid.chunkChanged(chunk.getPos(), false);
        }
    }

    public void chunkStorageChanged(ClientLevel world, ChunkPos center) {
        terrain.storageChanged(world, center);
    }

    public void chunkBiomesChanged(LevelChunk chunk) {
        terrain.chunkReplaced(chunk);
        remoteCache.changed(chunk);
        if (voxyIngest != null && chunk.getLevel() instanceof ClientLevel clientLevel) {
            voxyIngest.chunkChanged(clientLevel, chunk.getPos());
        }
        if (level == chunk.getLevel()) {
            precipitation.chunkReplaced(chunk.getPos());
        }
    }

    public void chunkDropped(ClientLevel changedLevel, ChunkPos pos) {
        remoteCache.dropped(changedLevel, pos);
        if (voxyIngest != null) voxyIngest.chunkDropped(changedLevel, pos);
        if (level != changedLevel) return;
        terrain.chunkDropped(pos);
        precipitation.chunkDropped(pos);
        waterGrid.chunkChanged(pos, true);
    }

    RemoteChunkCache remoteCache() {
        return remoteCache;
    }

    public void captureCamera(Camera camera, CameraRenderState state, float partialTick) {
        if (extractionStarted != 0 && renderStarted == 0 && state.initialized && !state.isPanoramicMode
                && camera == McView.main(Minecraft.getInstance().gameRenderer)) {
            Entity entity = McView.entity(camera);
            boolean detached = camera.isDetached();
            if (entity != motionEntity || teleportEpoch != motionTeleportEpoch || detached != motionDetached) {
                motionEpoch++;
                motionEntity = entity;
                motionTeleportEpoch = teleportEpoch;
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
        if (controlShm == null || connection == null || !mayStream(connection)
                || level == null || terrainFailed || !state.initialized || state.isPanoramicMode) {
            return;
        }
        float verticalScale = Math.abs(state.projectionMatrix.m11());
        float aspect = verticalScale / Math.abs(state.projectionMatrix.m00());
        float verticalFov = (float) Math.toDegrees(2 * Math.atan(1.0 / verticalScale));
        if (!(verticalFov > 0.1f && verticalFov < 179.0f) || !Float.isFinite(aspect) || aspect <= 0) {
            return;
        }
        lastEyeX = state.pos.x;
        lastEyeY = state.pos.y;
        lastEyeZ = state.pos.z;
        lastVerticalFov = verticalFov;
        lastAspectRatio = aspect;
        hasEyePose = true;
        Minecraft client = Minecraft.getInstance();
        int width = client.getWindow().getWidth();
        int height = client.getWindow().getHeight();
        int generation = BridgePresentation.viewportGeneration(connection, width, height);
        if (generation != 0) {
            float framebufferAspect = (float) width / height;
            if (!(Math.abs(aspect - framebufferAspect) <= framebufferAspect * 0.0001f)) {
                generation = 0;
            }
        }
        lastViewportGeneration = generation;
        publishControlState(client, false);

        LocalPlayer player = client.player;
        int playerView = DynamicSceneStream.playerView(camera, player);
        Vec3 playerPosition = playerView != BridgeWire.PLAYER_VIEW_NONE ? player.getPosition(partialTick) : Vec3.ZERO;

        Vector3fc forward = McView.forward(camera);
        Vector3fc up = McView.up(camera);
        ExternalLodStream lodStream = connection.externalLod();
        if (lodStream != null && camera == McView.main(client.gameRenderer)) {
            lodStream.captureVoxyCamera(sceneSerial, teleportEpoch, generation, width, height, state.pos.x, state.pos.y, state.pos.z,
                    forward.x(), forward.y(), forward.z(), up.x(), up.y(), up.z(), Math.abs(state.projectionMatrix.m00()),
                    verticalScale, -state.projectionMatrix.m20(), -state.projectionMatrix.m21());
        }
        ByteBuffer pose = cameraPose.clear().putInt(sceneSerial);
        pose.putDouble(state.pos.x).putDouble(state.pos.y).putDouble(state.pos.z);
        pose.putFloat(forward.x()).putFloat(forward.y()).putFloat(forward.z());
        pose.putFloat(up.x()).putFloat(up.y()).putFloat(up.z());
        pose.putFloat(verticalFov).putFloat(aspect);
        pose.putInt(connection.appliedLookSerial());
        pose.put((byte) playerView).putDouble(playerPosition.x).putDouble(playerPosition.y).putDouble(playerPosition.z);
        pose.putInt(connection.appliedLookCapture());
        int movementFlags = 0;
        if (playerView != BridgeWire.PLAYER_VIEW_NONE) {
            movementFlags = ControlSharedMemory.CAMERA_MOVEMENT_KNOWN;
            if (player.onGround() && !player.getAbilities().flying && !player.isFallFlying()
                    && !player.isSpectator() && !player.isPassenger() && !player.isInWater()) {
                movementFlags |= ControlSharedMemory.CAMERA_GROUNDED_ON_FOOT;
            }
        }
        pose.put((byte) movementFlags);
        pose.putInt(ControlSharedMemory.CAMERA_VIEWPORT_GENERATION_OFFSET, generation);
        controlShm.publishCamera(pose);
    }

    public void captureEnvironment(Minecraft client, Camera camera, CameraRenderState state, float partialTick) {
        if (!sampleEnvironment || connection == null || level == null || client.level != level
                || terrainFailed || !state.initialized || state.isPanoramicMode) {
            return;
        }
        sampleEnvironment = false;
        boolean extended = connection.controlShm.supports(ControlSharedMemory.CAP_NETHER_ATMOSPHERE);
        EnvironmentState environment = EnvironmentState.sample(client, level, camera, state, partialTick);
        if (!environment.equals(advertisedEnvironment) || extended != advertisedEnvironmentExtended) {
            connection.sendEnvironment(environment.encode(sceneSerial, extended));
            advertisedEnvironment = environment;
            advertisedEnvironmentExtended = extended;
        }
    }

    private record MeshOptions(boolean ambientOcclusion, boolean cutoutLeaves, int biomeBlendRadius,
                               boolean connectedGlass, boolean cullInnerLeaves) {}

    private record NearRange(int effective, int option, int server, int reasons) {}

    private record VideoSettings(int viewDistance, int fpsLimit, int flags, int filtering, int anisotropy) {
        private static VideoSettings read(Minecraft minecraft) {
            int fps = minecraft.options.framerateLimit().get();
            int flags = (minecraft.options.enableVsync().get() ? 1 : 0)
                    | (McClient.idleLimit().filter(limit -> limit.enabled(minecraft.options)).isPresent() ? 2 : 0);
            BridgeSettings.TerrainFiltering terrainFiltering = BridgeSettings.currentTerrainFiltering();
            int filtering = terrainFiltering.wireValue;
            int anisotropy = terrainFiltering == BridgeSettings.TerrainFiltering.ANISOTROPIC
                    ? BridgeSettings.currentTerrainAnisotropy() : 1;
            return new VideoSettings(BridgeMath.clamp(minecraft.options.getEffectiveRenderDistance(), 2, BridgeWire.MAX_VIEW_DISTANCE),
                    fps == BridgeWire.UNLIMITED_FPS ? 0 : fps, flags, filtering, anisotropy);
        }
    }
}
