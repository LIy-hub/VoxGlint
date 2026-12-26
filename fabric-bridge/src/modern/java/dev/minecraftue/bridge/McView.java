package dev.minecraftue.bridge;

import net.minecraft.client.Camera;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientPacketListener;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.state.GameRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.model.ModelBakery;
import net.minecraft.core.BlockPos;
import net.minecraft.util.Mth;
import net.minecraft.world.effect.MobEffects;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.level.material.FogType;
import net.minecraft.world.phys.Vec3;
import org.joml.Quaternionf;
import org.joml.Vector3fc;
import dev.minecraftue.bridge.mixin.GuiRenderStateAccessor;
import net.minecraft.client.gui.components.debug.DebugScreenEntries;

final class McView {
    private McView() {}
    static Camera main(GameRenderer renderer) { return renderer.mainCamera(); }
    static CameraRenderState camera(GameRenderState state) { return state.levelRenderState.cameraRenderState; }
    static Entity entity(Camera camera) { return camera.entity(); }
    static Vec3 eye(Camera camera) { return camera.position(); }
    static BlockPos block(Camera camera) { return camera.blockPosition(); }
    static Vector3fc up(Camera camera) { return camera.upVector(); }
    static Vector3fc forward(Camera camera) { return camera.forwardVector(); }
    static Quaternionf mulCameraRotation(Quaternionf out, Camera camera) { return out.mul(camera.rotation()); }
    static float yaw(Camera camera) { return camera.yRot(); }
    static float pitch(Camera camera) { return camera.xRot(); }
    static float tick(Camera camera, DeltaTracker delta) { return camera.getCameraEntityPartialTicks(delta); }
    static boolean air(FogType fog) { return fog == null || fog == FogType.NONE || fog == FogType.ATMOSPHERIC; }

    static boolean loaded(ClientPacketListener listener) { return listener.hasClientLoaded(); }
    static Runnable compiled(ClientPacketListener listener) { return listener.getPlayerCompiledSectionCallback(); }
    static boolean hidden(Minecraft mc) { return mc.gui.hud.isHidden(); }
    static boolean hidden(GameRenderState state) { return state.guiRenderState.isHudHidden; }
    static boolean firstPerson(GameRenderState state) { return state.optionsRenderState.cameraType.isFirstPerson(); }
    static boolean sleeping(CameraRenderState state) { return state.entityRenderState.isSleeping; }
    static boolean debugCrosshair(Minecraft mc) {
        return mc.debugEntries.isCurrentlyEnabled(DebugScreenEntries.THREE_DIMENSIONAL_CROSSHAIR);
    }
    static float vignette(Minecraft mc) {
        return mc.options.vignette().get() ? Math.clamp(mc.gui.hud.vignetteBrightness, 0.0f, 1.0f) : 0.0f;
    }
    static float portal(LocalPlayer p, float tick) { return Mth.lerp(tick, p.oPortalEffectIntensity, p.portalEffectIntensity); }
    static float nausea(LocalPlayer p, float tick) { return p.getEffectBlendFactor(MobEffects.NAUSEA, tick); }
    static float effectScale(GameRenderState state) { return state.optionsRenderState.screenEffectScale; }
    static float blur(GameRenderState state) {
        return ((GuiRenderStateAccessor) state.guiRenderState).minecraftUe$getFirstStratumAfterBlur() == Integer.MAX_VALUE
                ? -1 : (float) state.optionsRenderState.menuBackgroundBlurriness;
    }
    static float hurt(CameraRenderState state) {
        var entity = state.entityRenderState;
        return entity.isLiving && entity.hurtTime > 0 && entity.hurtDuration > 0
                ? Math.clamp(entity.hurtTime / (float) entity.hurtDuration, 0, 1) : 0;
    }
    static TextureAtlasSprite fire(Minecraft mc) { return mc.getAtlasManager().get(ModelBakery.FIRE_1); }
}
