package dev.minecraftue.bridge;

import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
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
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.level.material.FogType;
import net.minecraft.world.phys.Vec3;
import org.joml.Vector3fc;

final class McView extends McLegacyView {
    private McView() {}
    static Camera main(GameRenderer renderer) { return renderer.getMainCamera(); }
    static CameraRenderState camera(GameRenderState state) { return state.camera(); }
    static Entity entity(Camera camera) { return camera.getEntity(); }
    static Vec3 eye(Camera camera) { return camera.getPosition(); }
    static BlockPos block(Camera camera) { return camera.getBlockPosition(); }
    static Vector3fc up(Camera camera) { return camera.getUpVector(); }
    static Vector3fc forward(Camera camera) { return camera.getLookVector(); }
    static float yaw(Camera camera) { return camera.getYRot(); }
    static float pitch(Camera camera) { return camera.getXRot(); }
    static boolean air(FogType fog) { return fog == null || fog == FogType.NONE; }

    static boolean hidden(Minecraft mc) { return mc.options.hideGui; }
    static boolean hidden(GameRenderState state) { return state.hidden(); }
    static boolean firstPerson(GameRenderState state) { return state.firstPerson(); }
    static boolean sleeping(CameraRenderState state) { return state.entity instanceof LivingEntity e && e.isSleeping(); }
    static float vignette(Minecraft mc) { return Minecraft.useFancyGraphics() ? Mth.clamp(mc.gui.vignetteBrightness, 0, 1) : 0; }
    static float portal(LocalPlayer p, float tick) { return Mth.lerp(tick, p.oSpinningEffectIntensity, p.spinningEffectIntensity); }
    static float nausea(LocalPlayer p, float tick) { return p.hasEffect(MobEffects.CONFUSION) ? portal(p, tick) : 0; }
    static float effectScale(GameRenderState state) { return state.effectScale(); }
    static float blur(GameRenderState state) { return state.blur(); }
    static float hurt(CameraRenderState state) {
        return state.entity instanceof LivingEntity e && e.hurtDuration > 0
                ? Mth.clamp((e.hurtTime - state.tick) / e.hurtDuration, 0, 1) : 0;
    }
    static TextureAtlasSprite fire(Minecraft mc) { return ModelBakery.FIRE_1.sprite(); }
}
