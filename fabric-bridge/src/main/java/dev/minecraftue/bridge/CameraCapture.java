package dev.minecraftue.bridge;

import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.world.phys.Vec3;
import org.joml.Vector3fc;

/** Owns actual camera SHM publication; host retains motion diagnostic timing. */
final class CameraCapture {
    private final SessionSurroundings surroundings = new SessionSurroundings();
    private final BridgeConnectionSession session;
    private final ControlHistory controlHistory;
    private final ControlCapture controlCapture;
    private final VisualEffectsCapture visualEffects;
    private final CameraPoseBuffer pose = new CameraPoseBuffer(ControlSharedMemory.CAMERA_SAMPLE_BYTES,
            ControlSharedMemory.CAMERA_VIEWPORT_GENERATION_OFFSET);

    CameraCapture(BridgeConnectionSession session, ControlHistory controlHistory,
                  ControlCapture controlCapture, VisualEffectsCapture visualEffects) {
        this.session = session;
        this.controlHistory = controlHistory;
        this.controlCapture = controlCapture;
        this.visualEffects = visualEffects;
    }

    void capture(Camera camera, CameraRenderState state, float partialTick, ClientLevel level, ScenePublication scene) {
        if (session.controlShm() == null || session.peer() == null || !session.mayStream(session.peer())
                || level == null || scene.terrainFailed() || !state.initialized || state.isPanoramicMode) {
            return;
        }
        float verticalScale = Math.abs(state.projectionMatrix.m11());
        float aspect = verticalScale / Math.abs(state.projectionMatrix.m00());
        float verticalFov = (float) Math.toDegrees(2 * Math.atan(1.0 / verticalScale));
        if (!CameraPoseBuffer.validProjection(verticalFov, aspect)) {
            return;
        }
        controlHistory.captureEyePose(state.pos.x, state.pos.y, state.pos.z, verticalFov, aspect);
        Minecraft client = Minecraft.getInstance();
        int width = client.getWindow().getWidth();
        int height = client.getWindow().getHeight();
        int generation = BridgePresentation.viewportGeneration(session.peer(), width, height);
        generation = CameraPoseBuffer.checkViewportAspect(generation, width, height, aspect);
        visualEffects.setViewportGeneration(generation);
        controlCapture.publishControlState(client, false, false, session.controlShm(), level, scene.terrainFailed(),
                scene.allocated(), session.selectionOutlineSupported());

        LocalPlayer player = client.player;
        int playerView = DynamicSceneStream.playerView(camera, player);
        Vec3 playerPosition = playerView != BridgeWire.PLAYER_VIEW_NONE ? player.getPosition(partialTick) : Vec3.ZERO;

        Vector3fc forward = McView.forward(camera);
        Vector3fc up = McView.up(camera);
        ExternalLodStream lodStream = session.peer().externalLod();
        if (lodStream != null && camera == McView.main(client.gameRenderer)) {
            lodStream.captureVoxyCamera(scene.allocated(), controlHistory.teleportEpoch(), generation, width, height, state.pos.x, state.pos.y, state.pos.z,
                    forward.x(), forward.y(), forward.z(), up.x(), up.y(), up.z(), Math.abs(state.projectionMatrix.m00()),
                    verticalScale, -state.projectionMatrix.m20(), -state.projectionMatrix.m21());
        }
        pose.begin(scene.allocated());
        pose.position(state.pos.x, state.pos.y, state.pos.z);
        pose.forward(forward.x(), forward.y(), forward.z());
        pose.up(up.x(), up.y(), up.z());
        pose.projection(verticalFov, aspect);
        pose.appliedLookSerial(session.peer().appliedLookSerial());
        pose.playerView(playerView, playerPosition.x, playerPosition.y, playerPosition.z);
        pose.appliedLookCapture(session.peer().appliedLookCapture());
        int movementFlags = 0;
        if (playerView != BridgeWire.PLAYER_VIEW_NONE) {
            movementFlags = ControlSharedMemory.CAMERA_MOVEMENT_KNOWN;
            if (player.onGround() && !player.getAbilities().flying && !player.isFallFlying()
                    && !player.isSpectator() && !player.isPassenger() && !player.isInWater()) {
                movementFlags |= ControlSharedMemory.CAMERA_GROUNDED_ON_FOOT;
            }
        }
        var encoded = pose.finish(movementFlags, generation);
        session.controlShm().publishCamera(encoded);
        if (SessionPerf.ACTIVE) surroundings.sample(level, scene.allocated(), state.pos, forward);
    }
}
