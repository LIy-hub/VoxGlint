package dev.minecraftue.bridge;

import dev.minecraftue.api.VoxGlintApi;
import dev.minecraftue.bridge.diag.JsonWriter;

import java.util.Map;

/** Preserves the distinction between installed adapters, negotiated capabilities, and visual evidence. */
final class BridgeCompatibility {
    private BridgeCompatibility() {}

    static Map<String, Object> snapshot(LocalTransport.Connection connection, ExternalLodStream.Status lod,
                                        boolean voxGlintActive) {
        Long peer = connection == null || connection.controlShm == null ? null : connection.controlShm.peerCapabilities();
        var settings = FarTerrainSettings.current();
        return JsonWriter.object("sodium", SodiumCompat.adaptationStatus(), "iris", IrisCompat.adaptationStatus(voxGlintActive),
                "externalLod", JsonWriter.object("enabled", settings.enabled(), "requested", settings.source(),
                        "state", lod.reason(), "scene", lod.scene(), "epoch", lod.epoch(), "memoryPressure", lod.memoryPressure(),
                        "voxy", ExternalLodHooks.adaptationStatus(ExternalLodEncoder.VOXY, lod, peer),
                        "distantHorizons", ExternalLodHooks.adaptationStatus(ExternalLodEncoder.DH, lod, peer)),
                "translator", JsonWriter.object("apiVersion", VoxGlintApi.API_VERSION, "peerConnected", peer != null,
                        "peerApiLights", supports(peer, ControlSharedMemory.CAP_API_LIGHTS),
                        "peerExtendedDynamicLimits", supports(peer, ControlSharedMemory.CAP_EXTENDED_DYNAMIC_LIMITS),
                        "peerExtendedAtlas", supports(peer, ControlSharedMemory.CAP_EXTENDED_ATLAS),
                        "peerRenderStates", supports(peer, ControlSharedMemory.CAP_DYNAMIC_RENDER_STATES),
                        "peerAdditiveLayers", supports(peer, ControlSharedMemory.CAP_DYNAMIC_RENDER_STATES
                                | ControlSharedMemory.CAP_DYNAMIC_SPECIAL_MATERIALS),
                        "screenValidation", "unverified", "recovery", "native capture where available or /voxglint native"));
    }

    private static Boolean supports(Long peer, long required) {
        return peer == null ? null : (peer & required) == required;
    }
}
