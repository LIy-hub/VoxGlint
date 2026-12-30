package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.PoseStack;
import dev.minecraftue.bridge.translator.TranslatorDiagnosticsSnapshot;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.state.GameRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.phys.Vec3;

import java.util.List;
import java.util.Map;
import java.util.function.Consumer;

/** Owns actual near-world and dynamic producers; host owns scene and presentation authority. */
final class SceneCapture {
    private final WaterGridStream waterGrid = new WaterGridStream();
    private final SceneMeshStream terrain = new SceneMeshStream(waterGrid);
    private final ClipmapMaterialResolver clipmapMaterials = new ClipmapMaterialResolver();
    private final SceneEffectsStream effects = new SceneEffectsStream();
    private final DynamicSceneStream dynamic = new DynamicSceneStream();
    private final BeaconSceneStream beacons = new BeaconSceneStream();
    private final PrecipitationGridStream precipitation = new PrecipitationGridStream();
    private final LightningStream lightning = new LightningStream();
    private FluidRuns.Profile advertisedEyeProfile;
    private final SceneCaptureHistory<BlockStateModelSet, Object, EnvironmentState> history = new SceneCaptureHistory<>();

    boolean basisChanged(BlockStateModelSet models, Object atlas, SceneCaptureHistory.MeshOptions options) {
        return history.basisChanged(models, atlas, options);
    }

    void selectBasis(BlockStateModelSet models, Object atlas, SceneCaptureHistory.MeshOptions options) {
        history.selectBasis(models, atlas, options);
    }

    void resetWorldStreams() {
        terrain.reset();
        effects.reset();
        dynamic.reset();
        beacons.reset();
        precipitation.reset();
        waterGrid.reset();
        lightning.reset();
    }

    void endSessionStreams() {
        terrain.reset();
        dynamic.reset();
        beacons.reset();
    }

    void closeStreams() {
        terrain.close();
        dynamic.reset();
        beacons.reset();
    }

    void fallbackStreams() {
        terrain.reset();
        effects.reset();
        dynamic.reset();
        beacons.reset();
    }

    void resetEnvironment() {
        history.resetEnvironment();
        advertisedEyeProfile = null;
    }

    int beginWaterGrid(boolean topology, boolean revisions, boolean habitat) {
        int flags = waterGrid.beginScene(topology, revisions);
        return flags | waterGrid.enableHabitat(habitat);
    }

    FluidProfiles fluids() { return terrain.fluids(); }
    void requestEnvironmentSample() { history.requestEnvironmentSample(); }

    void start(Minecraft minecraft, ClientLevel currentLevel, TextureAtlas currentAtlas, BridgeConnectionSession session, FluidProfiles profiles) {
        boolean extendedAtlas = session.peer().controlShm.supports(ControlSharedMemory.CAP_EXTENDED_ATLAS);
        terrain.start(minecraft, currentLevel, currentAtlas,
                session.peer().controlShm.supports(ControlSharedMemory.CAP_STAINED_GLASS),
                session.peer().controlShm.supports(ControlSharedMemory.CAP_TERRAIN_EDIT_BATCH),
                extendedAtlas, profiles);
        dynamic.configure(session.peer().controlShm, extendedAtlas);
        var atlasLayout = terrain.blockAtlasLayout();
        dynamic.trackBlockAtlas(currentAtlas, atlasLayout.mips(), atlasLayout.scaleShift());
    }

    void tick(Minecraft minecraft, ClientLevel level, BridgeConnectionSession session, ScenePublication scene) {
        if (!clipmapMaterials.tick(session.peer(), scene.allocated(), minecraft, level, history.modelSource())) return;
        Vec3 eye = minecraft.player.getEyePosition();
        // The UE acknowledgement follows the block atlas and initial terrain meshes in the reliable stream.
        if (session.peer().readyScene == scene.allocated()) {
            long effectsAt = SessionPerf.ACTIVE ? System.nanoTime() : 0;
            effects.tick(session.peer(), scene.allocated(), minecraft, level, history.modelSource(), eye);
            SessionPerf.span("effects", effectsAt);
            long waterGridAt = SessionPerf.ACTIVE ? System.nanoTime() : 0;
            waterGrid.tick(session.peer(), scene.allocated(), level, minecraft.player.chunkPosition(),
                    session.advertisements().video().viewDistance(), terrain.fluids());
            SessionPerf.span("waterGrid", waterGridAt);
            long precipitationAt = SessionPerf.ACTIVE ? System.nanoTime() : 0;
            precipitation.tick(session.peer(), scene.allocated(), level, minecraft.player.chunkPosition(),
                    session.advertisements().video().viewDistance());
            SessionPerf.span("precipitation", precipitationAt);
            long lightningAt = SessionPerf.ACTIVE ? System.nanoTime() : 0;
            lightning.tick(session.peer(), scene.allocated(), level);
            SessionPerf.span("lightning", lightningAt);
            long beaconsAt = SessionPerf.ACTIVE ? System.nanoTime() : 0;
            beacons.tick(session.peer(), scene.allocated(), level);
            SessionPerf.span("beacons", beaconsAt);
        }
        long terrainAt = SessionPerf.ACTIVE ? System.nanoTime() : 0;
        terrain.tick(session.peer(), scene.allocated(), SectionPos.of(minecraft.player),
                eye, session.advertisements().video().viewDistance());
        SessionPerf.span("terrain", terrainAt);
    }

    void captureEnvironment(Minecraft client, Camera camera, CameraRenderState state, float partialTick,
                            ClientLevel level, BridgeConnectionSession session, ScenePublication scene) {
        if (!history.environmentSamplePending() || session.peer() == null || level == null || client.level != level
                || scene.terrainFailed() || !state.initialized || state.isPanoramicMode) {
            return;
        }
        history.consumeEnvironmentSample();
        boolean extended = session.peer().controlShm.supports(ControlSharedMemory.CAP_NETHER_ATMOSPHERE);
        var eyeProfile = terrain.fluids().eyeFluid(level, camera, state);
        EnvironmentState environment = EnvironmentState.sample(client, level, camera, state, partialTick, eyeProfile);
        if (history.environmentChanged(environment, extended) || eyeProfile != advertisedEyeProfile) {
            session.peer().sendEnvironment(environment.encode(scene.allocated(), extended, eyeProfile));
            advertisedEyeProfile = eyeProfile;
            history.environmentSent(environment, extended);
        }
    }

    void captureDynamic(LocalTransport.Connection peer, int scene, Minecraft client, ClientLevel level, Camera camera,
                        GameRenderState renderState, McFrameTime delta, Consumer<PoseStack> handEffects, boolean forceAuthoritative) {
        dynamic.capture(peer, scene, client, level, camera, renderState, delta, handEffects, forceAuthoritative);
    }

    void atlasAnimated(TextureAtlas atlas) { dynamic.atlasAnimated(atlas); }
    List<TranslatorDiagnosticsSnapshot> translatorDiagnostics() { return dynamic.translatorDiagnostics(); }
    boolean retryTranslator(String id) { return dynamic.retryTranslator(id); }
    Map<String, Object> claimStats() { return dynamic.claimStats(); }
    Map<String, Object> translatorOutcomes() { return dynamic.translatorOutcomes(); }
    Map<String, Object> translatorClaims() { return dynamic.translatorClaims(); }
    Map<String, Object> dynamicDiagnostics() { return dynamic.diagnostics(); }
    TerrainAtlasCache.Layout blockAtlasLayout() { return terrain.blockAtlasLayout(); }
    Map<String, Object> sectionStatus(SectionPos section) { return terrain.sectionStatus(section); }
    void timeEdits(int request) { terrain.timeEdits(request); }

    void publishReadyEdit(LocalTransport.Connection peer, int scene, ClientLevel level) {
        terrain.publishReadyEdit(peer, scene, level);
    }

    void blockChanged(ClientLevel level, BlockPos pos) { terrain.blockChanged(level, pos); }
    void lightChanged(ClientLevel level, SectionPos section) { terrain.lightChanged(level, section); }
    void chunkReplaced(LevelChunk chunk) { terrain.chunkReplaced(chunk); }
    void storageChanged(ClientLevel level, ChunkPos center, boolean current) {
        terrain.storageChanged(level, center);
        if (current) waterGrid.storageChanged(level);
    }

    // Hooks are intentionally split around cache/LOD host side effects.
    void blockWeatherChanged(BlockPos pos) {
        precipitation.blockChanged(pos);
        waterGrid.blockChanged(pos);
    }

    void chunkWeatherChanged(ChunkPos pos) {
        precipitation.chunkReplaced(pos);
        waterGrid.chunkChanged(pos, false);
    }

    void chunkDropped(ChunkPos pos) {
        terrain.chunkDropped(pos);
        precipitation.chunkDropped(pos);
        waterGrid.chunkChanged(pos, true);
    }
}
