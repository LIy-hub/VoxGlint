package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.UUID;

/**
 * 64-byte cache-line aligned shared memory for per-frame visual effects,
 * camera deltas, rigid camera bob, and screen-effect parameters.
 * Layout matches ue-renderer/Source/MinecraftUEViewer/Private/BridgeShmProtocol.h byte-for-byte.
 */
final class VisualEffectsSharedMemory implements AutoCloseable {
    static final int MAGIC = BridgeWire.MAGIC;
    static final int VERSION = BridgeWire.VERSION;
    static final int STRUCT_VERSION = 1;
    static final int PAYLOAD_BYTES = 256;
    static final long TOTAL_BYTES = 512L;

    static final int FLAG_FORCE_AUTHORITATIVE = 1 << 0;
    static final int FLAG_HANDS_VISIBLE = 1 << 1;
    static final int FLAG_SCOPING = 1 << 2;
    static final int FLAG_SHOW_LOCAL_PLAYER_FP = 1 << 3;
    static final int FLAG_ON_FIRE = 1 << 4;
    static final int FLAG_SUFFOCATING = 1 << 5;
    static final int FLAG_RENDER_3D_CROSSHAIR = 1 << 6;
    static final int FLAG_BOB_VALID = 1 << 7;
    static final int FLAG_CAM_DELTA_VALID = 1 << 8;
    static final int FLAG_HUD_VIGNETTE_SUPPRESSED = 1 << 9;
    static final int FLAG_IS_PAUSED = 1 << 10;
    static final int FLAG_CUSTOM_FLUID_FOG = 1 << 11;
    static final int FLAG_ITEM_ACTIVATION_ACTIVE = 1 << 12;

    static final int POST_FILTER_NONE = 0;
    static final int POST_FILTER_CREEPER = 1;
    static final int POST_FILTER_SPIDER = 2;
    static final int POST_FILTER_INVERT = 3;
    static final int POST_FILTER_CUSTOM_UNSUPPORTED = 255;

    private static final int MAPPING_SIZE_OFFSET = 16;
    private static final int STRUCT_VERSION_OFFSET = 24;
    private static final int PAYLOAD_BYTES_OFFSET = 28;
    private static final int SEQ_OFFSET = 64;
    private static final int DATA_OFFSET = 128;

    private final UUID id = UUID.randomUUID();
    private final SharedMemory memory;
    private final ByteBuffer segment;
    private final ByteBuffer stateBytes = ByteBuffer.allocate(PAYLOAD_BYTES).order(ByteOrder.LITTLE_ENDIAN);
    private boolean closed;
    private long seq;

    VisualEffectsSharedMemory(long nonce) {
        memory = SharedMemory.create(id, TOTAL_BYTES);
        segment = memory.buffer();
        SharedWords.INT.set(segment, 0, MAGIC);
        SharedWords.INT.set(segment, 4, VERSION);
        SharedWords.LONG.set(segment, 8, nonce);
        SharedWords.LONG.set(segment, MAPPING_SIZE_OFFSET, TOTAL_BYTES);
        SharedWords.INT.set(segment, STRUCT_VERSION_OFFSET, STRUCT_VERSION);
        SharedWords.INT.set(segment, PAYLOAD_BYTES_OFFSET, PAYLOAD_BYTES);
        for (int offset = 32; offset < SEQ_OFFSET; offset += Long.BYTES) {
            SharedWords.LONG.set(segment, offset, 0L);
        }
    }

    UUID id() {
        return id;
    }

    ByteBuffer segment() {
        return segment;
    }

    synchronized void publishState(StateSnapshot s) {
        if (closed) {
            return;
        }
        stateBytes.clear();
        stateBytes.putInt(s.worldSerial)
                .putInt(s.flags)
                .putInt(s.frameTag)
                .putInt(s.cameraEntityEpoch)
                .putDouble(s.camPosDeltaX)
                .putDouble(s.camPosDeltaY)
                .putDouble(s.camPosDeltaZ)
                .putDouble(s.effectiveMouseFactor)
                .putFloat(s.camRotDeltaQx)
                .putFloat(s.camRotDeltaQy)
                .putFloat(s.camRotDeltaQz)
                .putFloat(s.camRotDeltaQw)
                .putFloat(s.bobTransX)
                .putFloat(s.bobTransY)
                .putFloat(s.bobTransZ)
                .putFloat(s.bobRotQx)
                .putFloat(s.bobRotQy)
                .putFloat(s.bobRotQz)
                .putFloat(s.bobRotQw)
                .putFloat(s.handVerticalFov)
                .putFloat(s.vignetteDarkness)
                .putFloat(s.worldBorderWarning)
                .putFloat(s.portalIntensity)
                .putFloat(s.nauseaIntensity)
                .putFloat(s.screenEffectScale)
                .putFloat(s.spinningPhaseRad)
                .putFloat(s.menuBlurRadius)
                .putFloat(s.hurtFlash)
                .putFloat(s.fireOpacity)
                .putFloat(s.fireU0)
                .putFloat(s.fireV0)
                .putFloat(s.fireU1)
                .putFloat(s.fireV1)
                .putFloat(s.suffocateU0)
                .putFloat(s.suffocateV0)
                .putFloat(s.suffocateU1)
                .putFloat(s.suffocateV1)
                .putFloat(s.darknessFrame)
                .putFloat(s.nightVisionFrame)
                .putFloat(s.blindnessFrame)
                .putFloat(s.bossFogFrame)
                .putInt(s.postFilterId)
                .putInt(s.viewportGeneration)
                .putFloat(s.bobScaleX);
        for (int i = 0; i < 8; i++) {
            stateBytes.putLong(0L);
        }
        seq = SharedWords.publish(segment, SEQ_OFFSET, DATA_OFFSET, seq, stateBytes, PAYLOAD_BYTES);
    }

    @Override
    public synchronized void close() {
        if (!closed) {
            closed = true;
            memory.close();
        }
    }

    static final class StateSnapshot {
        int worldSerial;
        int flags;
        int frameTag;
        int cameraEntityEpoch;
        double camPosDeltaX;
        double camPosDeltaY;
        double camPosDeltaZ;
        double effectiveMouseFactor;
        float camRotDeltaQx;
        float camRotDeltaQy;
        float camRotDeltaQz;
        float camRotDeltaQw = 1.0f;
        float bobTransX;
        float bobTransY;
        float bobTransZ;
        float bobRotQx;
        float bobRotQy;
        float bobRotQz;
        float bobRotQw = 1.0f;
        float handVerticalFov;
        float vignetteDarkness;
        float worldBorderWarning;
        float portalIntensity;
        float nauseaIntensity;
        float screenEffectScale;
        float spinningPhaseRad;
        float menuBlurRadius;
        float hurtFlash;
        float fireOpacity;
        float fireU0;
        float fireV0;
        float fireU1;
        float fireV1;
        float suffocateU0;
        float suffocateV0;
        float suffocateU1;
        float suffocateV1;
        float darknessFrame = -1.0f;
        float nightVisionFrame = -1.0f;
        float blindnessFrame = -1.0f;
        float bossFogFrame = -1.0f;
        int postFilterId;
        int viewportGeneration;
        float bobScaleX = 1.0f;

        void reset() {
            worldSerial = 0;
            flags = 0;
            frameTag = 0;
            cameraEntityEpoch = 0;
            camPosDeltaX = 0.0;
            camPosDeltaY = 0.0;
            camPosDeltaZ = 0.0;
            effectiveMouseFactor = 0.0;
            camRotDeltaQx = 0.0f;
            camRotDeltaQy = 0.0f;
            camRotDeltaQz = 0.0f;
            camRotDeltaQw = 1.0f;
            bobTransX = 0.0f;
            bobTransY = 0.0f;
            bobTransZ = 0.0f;
            bobRotQx = 0.0f;
            bobRotQy = 0.0f;
            bobRotQz = 0.0f;
            bobRotQw = 1.0f;
            handVerticalFov = 0.0f;
            vignetteDarkness = 0.0f;
            worldBorderWarning = 0.0f;
            portalIntensity = 0.0f;
            nauseaIntensity = 0.0f;
            screenEffectScale = 0.0f;
            spinningPhaseRad = 0.0f;
            menuBlurRadius = 0.0f;
            hurtFlash = 0.0f;
            fireOpacity = 0.0f;
            fireU0 = 0.0f;
            fireV0 = 0.0f;
            fireU1 = 0.0f;
            fireV1 = 0.0f;
            suffocateU0 = 0.0f;
            suffocateV0 = 0.0f;
            suffocateU1 = 0.0f;
            suffocateV1 = 0.0f;
            darknessFrame = -1.0f;
            nightVisionFrame = -1.0f;
            blindnessFrame = -1.0f;
            bossFogFrame = -1.0f;
            postFilterId = POST_FILTER_NONE;
            viewportGeneration = 0;
            bobScaleX = 1.0f;
        }
    }
}
