package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.diag.JsonWriter;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.multiplayer.ClientPacketListener;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.LevelChunk;
import org.slf4j.Logger;

import java.util.Map;

/** Owns client-thread LOD publication history and the optional Voxy ingest. */
final class LodCapture {
    private static final Logger LOGGER = LogUtils.getLogger();
    private final LodPublicationHistory<FarTerrainSettings, FarTerrainSettings.ContractRequest, ChunkPos> history
            = new LodPublicationHistory<>();
    private VoxyClientIngest voxyIngest;

    void resetAdvertised() { history.resetAdvertised(); }
    LodPublicationHistory.NearRange advertisedNearRange() { return history.advertisedNearRange(); }

    boolean publishContract(Minecraft minecraft, ClientPacketListener listener, FarTerrainSettings settings,
                            LocalTransport.Connection connection, ScenePublication scene,
                            ConnectionAdvertisements<FarTerrainSettings> advertisements) {
        int option = BridgeMath.clamp(minecraft.options.renderDistance().get(), 2, 255);
        var request = history.request(settings, option, settings::contractRequest);
        boolean requestChanged = history.requestChanged(request);
        if (requestChanged) {
            if (!connection.sendTerrain(request.encode(scene.allocated()))) return false;
            history.acceptedRequest(request);
        }

        // Vanilla applies the server's announced radius on the client thread at login and on radius packets.
        int vanillaEffective = minecraft.options.getEffectiveRenderDistance();
        int effective = advertisements.video().viewDistance();
        int server = BridgeMath.clamp(listener.serverChunkRadius, 0, 255);
        int reasons = (option < request.nearRd() ? 1 : 0)
                | (server > 0 && server < Math.max(option, request.nearRd()) ? 2 : 0)
                | (vanillaEffective != effective ? 4 : 0)
                | (minecraft.getSingleplayerServer() != null ? 8 : 0);
        LodPublicationHistory.NearRange range = new LodPublicationHistory.NearRange(effective, option, server, reasons);
        ChunkPos center = minecraft.player.chunkPosition();
        long now = System.nanoTime();
        boolean rangeChanged = history.rangeChanged(range);
        if (history.needsNearState(requestChanged, rangeChanged, center, now)) {
            WorldBridge.DebugStats stats = connection.debugStats;
            int maxEdge = 2 * BridgeWire.MAX_VIEW_DISTANCE + 1;
            int synced = stats != null && stats.scene() == scene.allocated()
                    ? Math.min(stats.receivedColumns(), maxEdge * maxEdge) : 0;
            if (!connection.sendTerrain(BridgeWire.frame(BridgeWire.LOD_CLIENT_NEAR_STATE, BridgeWire.LOD_CLIENT_NEAR_STATE_BYTES)
                    .putInt(scene.allocated()).put((byte) effective).put((byte) option).put((byte) server).put((byte) reasons)
                    .putShort((short) synced).putInt(McWorld.x(center)).putInt(McWorld.z(center)).flip())) return false;
            if (requestChanged || rangeChanged) {
                LOGGER.info("VoxGlint LOD world={} policy={} policySource={} requestedNearRd={} nearSource={} "
                                + "effectiveNearRd={} clientOption={} serverRadius={} reasons=0x{} syncedColumns={} "
                                + "requestedFar={}/{}/{} (client CLI > clipmap JSON > Minecraft option/default)",
                        Integer.toUnsignedString(scene.allocated()), request.policy(), request.policySource(), request.nearRd(),
                        request.nearSource(), effective, option, server, Integer.toHexString(reasons), synced,
                        request.radius(), request.density(), request.maxVoxel());
            }
            history.acceptedNearState(range, center, now);
        }
        return true;
    }

    ExternalLodStream updateExternalLod(Minecraft minecraft, Object currentTexture, FarTerrainSettings settings,
                                        LocalTransport.Connection connection, ClientLevel level,
                                        ScenePublication scene, ConnectionAdvertisements<FarTerrainSettings> advertisements) {
        var stream = connection.externalLod();
        if (stream == null && connection.controlShm.supports(ControlSharedMemory.CAP_EXTERNAL_LOD_SHM)
                && ExternalLodStream.wantsStream(settings)) {
            stream = connection.startExternalLod();
        }
        if (stream != null) {
            var cameraEntity = minecraft.getCameraEntity();
            int option = BridgeMath.clamp(minecraft.options.renderDistance().get(), 2, 255);
            stream.update(level, scene.allocated(), (cameraEntity != null ? cameraEntity : minecraft.player).blockPosition(),
                    advertisements.video().viewDistance(), settings, System.identityHashCode(currentTexture),
                    history.request(settings, option, settings::contractRequest).strictMaxVoxel());
        }
        return stream;
    }

    void suspendExternalLod(LocalTransport.Connection connection) {
        if (voxyIngest != null) voxyIngest.clear();
        if (connection != null) {
            var stream = connection.externalLod();
            if (stream != null) stream.suspend();
        }
        if (ExternalLodHooks.renderOwned()) ExternalLodHooks.nativeOwnership(false);
    }

    void updateVoxyIngest(Minecraft minecraft, ClientLevel level, boolean sceneBridged, ScenePublication scene) {
        if (!sceneBridged || minecraft.level != level || !ExternalLodHooks.voxyIngestHooked()) {
            if (voxyIngest != null) voxyIngest.clear();
            return;
        }
        if (voxyIngest == null) voxyIngest = new VoxyClientIngest();
        var cameraEntity = minecraft.getCameraEntity();
        voxyIngest.tick(level, SectionPos.of(cameraEntity != null ? cameraEntity : minecraft.player), scene.allocated());
    }

    ExternalLodStream.Status externalLodStatus(LocalTransport.Connection connection) {
        var stream = connection == null ? null : connection.externalLod();
        return stream == null ? ExternalLodStream.Status.EMPTY : stream.snapshot();
    }

    Map<String, Object> voxyDiagnostics() {
        return voxyIngest == null ? JsonWriter.object("active", false) : voxyIngest.diagnostics();
    }

    void blockChanged(ClientLevel level, BlockPos pos) {
        if (voxyIngest != null) voxyIngest.sectionChanged(level, SectionPos.asLong(pos));
    }

    void lightChanged(ClientLevel level, SectionPos section) {
        if (voxyIngest != null) voxyIngest.sectionChanged(level, section.asLong());
    }

    void chunkChanged(LevelChunk chunk) {
        if (voxyIngest != null && chunk.getLevel() instanceof ClientLevel clientLevel) {
            voxyIngest.chunkChanged(clientLevel, chunk.getPos());
        }
    }

    void chunkDropped(ClientLevel level, ChunkPos pos) {
        if (voxyIngest != null) voxyIngest.chunkDropped(level, pos);
    }
}
