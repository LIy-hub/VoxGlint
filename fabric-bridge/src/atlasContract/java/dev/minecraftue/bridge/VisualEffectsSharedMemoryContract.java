package dev.minecraftue.bridge;

import net.minecraft.client.Camera;
import org.joml.Quaternionf;
import org.joml.Vector3f;

import java.nio.ByteOrder;
import java.util.UUID;

public final class VisualEffectsSharedMemoryContract {

    public static void main(String[] args) {
        verifyWireAndControlConstants();
        verifyCameraRotation();
        verifySharedMemoryLayoutAndSeqLock();
    }

    private static void verifyCameraRotation() {
        // Exercise the selected game's real camera, including its local axis convention.
        class TestCamera extends Camera {
            void aim(float yaw, float pitch) { setRotation(yaw, pitch); }
        }
        var camera = new TestCamera();
        var delta = new Quaternionf();
        for (float yaw : new float[] {0, 90, -135, 180, 731.25f}) {
            for (float pitch : new float[] {0, 37, -62, 90, -90}) {
                camera.aim(yaw, pitch);
                var original = new Quaternionf(camera.rotation());
                FramePublisher.cameraRotationDelta(camera, yaw, pitch, delta);
                check(original.equals(camera.rotation()), "Bridge mutated the live camera");
                check(delta.isFinite() && Math.abs(delta.w) > 0.99999f
                                && Math.abs(delta.x) + Math.abs(delta.y) + Math.abs(delta.z) < 1e-5f,
                        "Spurious first-person rotation at " + yaw + "/" + pitch + ": " + delta);

                // Keep genuine small camera offsets. Check both axes, not just the horizontal heading.
                camera.aim(yaw + 2, pitch + 1);
                FramePublisher.cameraRotationDelta(camera, yaw, pitch, delta);
                var view = new Quaternionf().rotationYXZ((float) Math.toRadians(180 - yaw),
                        (float) Math.toRadians(-pitch), 0).mul(delta);
                check(view.transform(new Vector3f(0, 0, -1)).distance(McView.forward(camera)) < 1e-5f
                                && view.transform(new Vector3f(0, 1, 0)).distance(McView.up(camera)) < 1e-5f,
                        "Lost camera offset at " + yaw + "/" + pitch);
            }
        }
    }

    private static void verifyWireAndControlConstants() {
        try {
            var totalBytesField = ControlSharedMemory.class.getDeclaredField("TOTAL_BYTES");
            totalBytesField.setAccessible(true);
            check(totalBytesField.getLong(null) == 6912L, "ControlSharedMemory.TOTAL_BYTES changed");
        } catch (ReflectiveOperationException e) {
            throw new AssertionError("Failed to inspect ControlSharedMemory.TOTAL_BYTES", e);
        }
        check(ControlSharedMemory.CAP_VISUAL_EFFECTS_SHM == (1L << 17), "CAP_VISUAL_EFFECTS_SHM mismatch");
        check(ControlSharedMemory.CAP_CAMERA_BOB_RIGID == (1L << 18), "CAP_CAMERA_BOB_RIGID mismatch");
        check(ControlSharedMemory.CAP_SCREEN_EFFECTS_V1 == (1L << 19), "CAP_SCREEN_EFFECTS_V1 mismatch");

        check(BridgeWire.VISUAL_EFFECTS_SHM == 45, "BridgeWire.VISUAL_EFFECTS_SHM mismatch");
        check(BridgeWire.VISUAL_EFFECTS_SHM_BYTES == 24, "BridgeWire.VISUAL_EFFECTS_SHM_BYTES mismatch");

        check(VisualEffectsSharedMemory.TOTAL_BYTES == 512L, "VisualEffects TOTAL_BYTES mismatch");
        check(VisualEffectsSharedMemory.STRUCT_VERSION == 1, "VisualEffects STRUCT_VERSION mismatch");
        check(VisualEffectsSharedMemory.PAYLOAD_BYTES == 256, "VisualEffects PAYLOAD_BYTES mismatch");

        check(VisualEffectsSharedMemory.FLAG_FORCE_AUTHORITATIVE == (1 << 0), "FLAG_FORCE_AUTHORITATIVE");
        check(VisualEffectsSharedMemory.FLAG_HANDS_VISIBLE == (1 << 1), "FLAG_HANDS_VISIBLE");
        check(VisualEffectsSharedMemory.FLAG_SCOPING == (1 << 2), "FLAG_SCOPING");
        check(VisualEffectsSharedMemory.FLAG_SHOW_LOCAL_PLAYER_FP == (1 << 3), "FLAG_SHOW_LOCAL_PLAYER_FP");
        check(VisualEffectsSharedMemory.FLAG_ON_FIRE == (1 << 4), "FLAG_ON_FIRE");
        check(VisualEffectsSharedMemory.FLAG_SUFFOCATING == (1 << 5), "FLAG_SUFFOCATING");
        check(VisualEffectsSharedMemory.FLAG_RENDER_3D_CROSSHAIR == (1 << 6), "FLAG_RENDER_3D_CROSSHAIR");
        check(VisualEffectsSharedMemory.FLAG_BOB_VALID == (1 << 7), "FLAG_BOB_VALID");
        check(VisualEffectsSharedMemory.FLAG_CAM_DELTA_VALID == (1 << 8), "FLAG_CAM_DELTA_VALID");
        check(VisualEffectsSharedMemory.FLAG_HUD_VIGNETTE_SUPPRESSED == (1 << 9), "FLAG_HUD_VIGNETTE_SUPPRESSED");
        check(VisualEffectsSharedMemory.FLAG_IS_PAUSED == (1 << 10), "FLAG_IS_PAUSED");
        check(VisualEffectsSharedMemory.FLAG_CUSTOM_FLUID_FOG == (1 << 11), "FLAG_CUSTOM_FLUID_FOG");
        check(VisualEffectsSharedMemory.FLAG_ITEM_ACTIVATION_ACTIVE == (1 << 12), "FLAG_ITEM_ACTIVATION_ACTIVE");

        check(VisualEffectsSharedMemory.POST_FILTER_NONE == 0, "POST_FILTER_NONE");
        check(VisualEffectsSharedMemory.POST_FILTER_CREEPER == 1, "POST_FILTER_CREEPER");
        check(VisualEffectsSharedMemory.POST_FILTER_SPIDER == 2, "POST_FILTER_SPIDER");
        check(VisualEffectsSharedMemory.POST_FILTER_INVERT == 3, "POST_FILTER_INVERT");
        check(VisualEffectsSharedMemory.POST_FILTER_CUSTOM_UNSUPPORTED == 255, "POST_FILTER_CUSTOM_UNSUPPORTED");
    }

    private static void verifySharedMemoryLayoutAndSeqLock() {
        long nonce = 0x1122334455667788L;
        try (VisualEffectsSharedMemory shm = new VisualEffectsSharedMemory(nonce)) {
            var seg = shm.segment().duplicate().order(ByteOrder.LITTLE_ENDIAN);
            check(seg.capacity() == 512L, "segment size must be 512");
            UUID id = shm.id();
            check(id != null, "id must not be null");

            // Header [0..63]
            check(seg.getInt(0) == BridgeWire.MAGIC, "header Magic mismatch");
            check(seg.getInt(4) == BridgeWire.VERSION, "header Version mismatch");
            check(seg.getLong(8) == nonce, "header Nonce mismatch");
            check(seg.getLong(16) == 512L, "header MappingBytes mismatch");
            check(seg.getInt(24) == 1, "header StructVersion mismatch");
            check(seg.getInt(28) == 256, "header PayloadBytes mismatch");
            for (int off = 32; off < 64L; off += Long.BYTES) {
                check(seg.getLong(off) == 0L, "header reserved bytes must be 0 at " + off);
            }
            check(seg.getLong(64) == 0L, "initial seq must be 0");

            // Populate every field at distinctive values and verify exact byte offsets.
            VisualEffectsSharedMemory.StateSnapshot s = new VisualEffectsSharedMemory.StateSnapshot();
            s.worldSerial = 7;
            s.flags = VisualEffectsSharedMemory.FLAG_BOB_VALID
                    | VisualEffectsSharedMemory.FLAG_CAM_DELTA_VALID
                    | VisualEffectsSharedMemory.FLAG_ITEM_ACTIVATION_ACTIVE;
            s.frameTag = 42;
            s.cameraEntityEpoch = 3;
            s.camPosDeltaX = 1.25;
            s.camPosDeltaY = -0.5;
            s.camPosDeltaZ = 2.75;
            s.effectiveMouseFactor = 0.0625;
            s.camRotDeltaQx = 0.1f;
            s.camRotDeltaQy = 0.2f;
            s.camRotDeltaQz = 0.3f;
            s.camRotDeltaQw = 0.9f;
            s.bobTransX = 0.11f;
            s.bobTransY = -0.22f;
            s.bobTransZ = 0.33f;
            s.bobRotQx = -0.05f;
            s.bobRotQy = 0.06f;
            s.bobRotQz = -0.07f;
            s.bobRotQw = 0.99f;
            s.handVerticalFov = 68.5f;
            s.vignetteDarkness = 0.4f;
            s.worldBorderWarning = 0.3f;
            s.portalIntensity = 0.8f;
            s.nauseaIntensity = 0.6f;
            s.screenEffectScale = 0.75f;
            s.spinningPhaseRad = 1.57f;
            s.menuBlurRadius = 5.0f;
            s.hurtFlash = 0.9f;
            s.fireOpacity = 0.9f;
            s.fireU0 = 0.125f;
            s.fireV0 = 0.25f;
            s.fireU1 = 0.1875f;
            s.fireV1 = 0.3125f;
            s.suffocateU0 = 0.5f;
            s.suffocateV0 = 0.625f;
            s.suffocateU1 = 0.5625f;
            s.suffocateV1 = 0.6875f;
            s.darknessFrame = 0.2f;
            s.nightVisionFrame = 0.85f;
            s.blindnessFrame = 0.1f;
            s.bossFogFrame = 0.5f;
            s.postFilterId = VisualEffectsSharedMemory.POST_FILTER_SPIDER;
            s.viewportGeneration = 9;
            s.bobScaleX = 1.05f;

            shm.publishState(s);
            check(seg.getLong(64) == 2L, "seq after first publish must be 2");

            int base = 128;
            check(seg.getInt(base + 0) == 7, "offset 0 worldSerial");
            check(seg.getInt(base + 4) == s.flags, "offset 4 flags");
            check(seg.getInt(base + 8) == 42, "offset 8 frameTag");
            check(seg.getInt(base + 12) == 3, "offset 12 cameraEntityEpoch");
            check(seg.getDouble(base + 16) == 1.25, "offset 16 camPosDeltaX");
            check(seg.getDouble(base + 24) == -0.5, "offset 24 camPosDeltaY");
            check(seg.getDouble(base + 32) == 2.75, "offset 32 camPosDeltaZ");
            check(seg.getDouble(base + 40) == 0.0625, "offset 40 effectiveMouseFactor");
            check(seg.getFloat(base + 48) == 0.1f, "offset 48 camRotDeltaQx");
            check(seg.getFloat(base + 52) == 0.2f, "offset 52 camRotDeltaQy");
            check(seg.getFloat(base + 56) == 0.3f, "offset 56 camRotDeltaQz");
            check(seg.getFloat(base + 60) == 0.9f, "offset 60 camRotDeltaQw");
            check(seg.getFloat(base + 64) == 0.11f, "offset 64 bobTransX");
            check(seg.getFloat(base + 68) == -0.22f, "offset 68 bobTransY");
            check(seg.getFloat(base + 72) == 0.33f, "offset 72 bobTransZ");
            check(seg.getFloat(base + 76) == -0.05f, "offset 76 bobRotQx");
            check(seg.getFloat(base + 80) == 0.06f, "offset 80 bobRotQy");
            check(seg.getFloat(base + 84) == -0.07f, "offset 84 bobRotQz");
            check(seg.getFloat(base + 88) == 0.99f, "offset 88 bobRotQw");
            check(seg.getFloat(base + 92) == 68.5f, "offset 92 handVerticalFov");
            check(seg.getFloat(base + 96) == 0.4f, "offset 96 vignetteDarkness");
            check(seg.getFloat(base + 100) == 0.3f, "offset 100 worldBorderWarning");
            check(seg.getFloat(base + 104) == 0.8f, "offset 104 portalIntensity");
            check(seg.getFloat(base + 108) == 0.6f, "offset 108 nauseaIntensity");
            check(seg.getFloat(base + 112) == 0.75f, "offset 112 screenEffectScale");
            check(seg.getFloat(base + 116) == 1.57f, "offset 116 spinningPhaseRad");
            check(seg.getFloat(base + 120) == 5.0f, "offset 120 menuBlurRadius");
            check(seg.getFloat(base + 124) == 0.9f, "offset 124 hurtFlash");
            check(seg.getFloat(base + 128) == 0.9f, "offset 128 fireOpacity");
            check(seg.getFloat(base + 132) == 0.125f, "offset 132 fireU0");
            check(seg.getFloat(base + 136) == 0.25f, "offset 136 fireV0");
            check(seg.getFloat(base + 140) == 0.1875f, "offset 140 fireU1");
            check(seg.getFloat(base + 144) == 0.3125f, "offset 144 fireV1");
            check(seg.getFloat(base + 148) == 0.5f, "offset 148 suffocateU0");
            check(seg.getFloat(base + 152) == 0.625f, "offset 152 suffocateV0");
            check(seg.getFloat(base + 156) == 0.5625f, "offset 156 suffocateU1");
            check(seg.getFloat(base + 160) == 0.6875f, "offset 160 suffocateV1");
            check(seg.getFloat(base + 164) == 0.2f, "offset 164 darknessFrame");
            check(seg.getFloat(base + 168) == 0.85f, "offset 168 nightVisionFrame");
            check(seg.getFloat(base + 172) == 0.1f, "offset 172 blindnessFrame");
            check(seg.getFloat(base + 176) == 0.5f, "offset 176 bossFogFrame");
            check(seg.getInt(base + 180) == 2, "offset 180 postFilterId");
            check(seg.getInt(base + 184) == 9, "offset 184 viewportGeneration");
            check(seg.getFloat(base + 188) == 1.05f, "offset 188 bobScaleX");
            for (int off = 192; off < 256L; off += Long.BYTES) {
                check(seg.getLong(base + off) == 0L, "payload reserved must be 0 at " + off);
            }

            // Reset defaults
            s.reset();
            shm.publishState(s);
            check(seg.getLong(64) == 4L, "seq after second publish must be 4");
            check(seg.getFloat(base + 60) == 1.0f, "reset camRotDeltaQw");
            check(seg.getFloat(base + 88) == 1.0f, "reset bobRotQw");
            check(seg.getFloat(base + 164) == -1.0f, "reset darknessFrame");
            check(seg.getFloat(base + 168) == -1.0f, "reset nightVisionFrame");
            check(seg.getFloat(base + 172) == -1.0f, "reset blindnessFrame");
            check(seg.getFloat(base + 176) == -1.0f, "reset bossFogFrame");
            check(seg.getFloat(base + 188) == 1.0f, "reset bobScaleX");
        }
    }

    private static void check(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }
}
