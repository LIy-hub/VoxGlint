package dev.minecraftue.bridge;

import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.state.GameRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.core.BlockPos;
import net.minecraft.resources.Identifier;
import net.minecraft.tags.FluidTags;
import net.minecraft.util.Mth;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.level.GameType;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.border.WorldBorder;
import net.minecraft.world.level.material.FogType;
import net.minecraft.world.phys.Vec3;
import org.joml.Quaternionf;
import org.joml.Vector3f;

/** Owns the real visual-effect snapshot producer. Host controls frame admission. */
final class VisualEffectsCapture {
    private final BridgeConnectionSession session;
    private final ControlHistory controlHistory;
    private final VisualEffectsHistory<Entity> history = new VisualEffectsHistory<>();
    private final VisualEffectsSharedMemory.StateSnapshot vfxState = new VisualEffectsSharedMemory.StateSnapshot();
    private final Quaternionf qDelta = new Quaternionf();

    VisualEffectsCapture(BridgeConnectionSession session, ControlHistory controlHistory) {
        this.session = session;
        this.controlHistory = controlHistory;
    }

    void resetScene() { history.resetScene(); }
    void setViewportGeneration(int value) { history.setViewportGeneration(value); }

    private boolean supportsVisualEffectsShm() {
        return session.controlShm() != null && session.controlShm().supports(ControlSharedMemory.CAP_VISUAL_EFFECTS_SHM);
    }

    private boolean supportsCameraBobRigid() {
        return session.controlShm() != null && session.controlShm().supports(ControlSharedMemory.CAP_CAMERA_BOB_RIGID);
    }

    private boolean supportsScreenEffects() {
        return session.controlShm() != null && session.controlShm().supports(ControlSharedMemory.CAP_SCREEN_EFFECTS_V1);
    }

    void beginFrame() {
        history.beginFrame();
    }

    void clearIfConnected(boolean sceneBridged, ScenePublication scene) {
        controlHistory.forceAuthoritativeLook(false);
        history.clearSnapshot();
        if (session.peer() == null) {
            return;
        }
        VisualEffectsSharedMemory shm = session.peer().visualEffectsShm();
        if (shm == null) {
            return;
        }
        vfxState.reset();
        vfxState.worldSerial = sceneBridged ? scene.allocated() : 0;
        vfxState.frameTag = history.nextFrameTag();
        vfxState.cameraEntityEpoch = history.cameraEntityEpoch();
        vfxState.viewportGeneration = history.viewportGeneration();
        shm.publishState(vfxState);
    }

    void updateMenuBlurAndRepublish(float blurRadius) {
        float clamped = history.updateMenuBlur(blurRadius);
        if (!supportsVisualEffectsShm() || session.peer() == null || !history.hasSnapshot()) {
            return;
        }
        VisualEffectsSharedMemory shm = session.peer().visualEffectsShm();
        if (shm == null || vfxState.menuBlurRadius == clamped) {
            return;
        }
        vfxState.frameTag = history.nextFrameTag();
        vfxState.menuBlurRadius = clamped;
        shm.publishState(vfxState);
    }

    boolean publish(Minecraft client, GameRenderer renderer, GameRenderState renderState, McFrameTime delta,
                    boolean bobValid, Vector3f bobTrans, Quaternionf bobRot, float bobScaleX,
                    ClientLevel level, ScenePublication scene, FluidProfiles profiles) {
        LocalPlayer player = client.player;
        Camera camera = McView.main(renderer);
        var cameraState = McView.camera(renderState);
        float cameraPartialTick = delta.camera();
        float partialTick = delta.world();

        boolean camInitialized = camera.isInitialized();
        Entity camEntity = camInitialized ? McView.entity(camera) : null;
        history.updateCameraEntity(camEntity);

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
                || VisualEffectsHistory.invalidLookDelta(yawDeltaDeg, pitchDeltaDeg);
        controlHistory.forceAuthoritativeLook(forceAuth);

        if (!supportsVisualEffectsShm()) {
            return forceAuth;
        }
        VisualEffectsSharedMemory shm = session.peer().ensureVisualEffectsShm();
        if (shm == null) {
            return forceAuth;
        }

        VisualEffectsSharedMemory.StateSnapshot s = vfxState;
        s.reset();
        s.worldSerial = scene.allocated();
        s.frameTag = history.nextFrameTag();
        s.cameraEntityEpoch = history.cameraEntityEpoch();
        s.viewportGeneration = history.viewportGeneration();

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
            if (controlHistory.hasEyeHeight()) {
                baseEyeX = Mth.lerp(cameraPartialTick, player.xo, player.getX());
                baseEyeY = Mth.lerp(cameraPartialTick, player.yo, player.getY())
                        + Mth.lerp(cameraPartialTick, controlHistory.prevEyeHeight(), controlHistory.currEyeHeight());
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
                ? cameraState.hudFov : controlHistory.lastVerticalFov();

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
        s.menuBlurRadius = history.captureMenuBlur(blur);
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
            // Active fluid proxies use an air model and must not occlude the underwater camera.
            if (blocking != null && profiles.proxy(blocking) == null) {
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

        if (isCustomFluidFog(level, camera, cameraState, profiles)) {
            flags |= VisualEffectsSharedMemory.FLAG_CUSTOM_FLUID_FOG;
        }
        s.postFilterId = resolvePostFilterId(McScene.effectActive(renderer), McScene.postEffect(renderer));
        s.flags = flags;
        history.acceptSnapshot();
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

    private static boolean isCustomFluidFog(ClientLevel level, Camera camera, CameraRenderState cameraState, FluidProfiles profiles) {
        var profile = profiles.eyeFluid(level, camera, cameraState);
        int family = profile == null ? 0 : profile.family();
        if (family != 0) return family == 1;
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

}
