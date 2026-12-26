package dev.minecraftue.bridge;

import dev.minecraftue.bridge.mixin.LoadStatusAccessor;
import net.minecraft.client.Camera;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientPacketListener;
import net.minecraft.client.player.AbstractClientPlayer;
import net.minecraft.resources.ResourceLocation;
import net.minecraft.world.effect.MobEffects;
import net.minecraft.world.entity.LivingEntity;
import org.joml.Quaternionf;

abstract class McLegacyView {
    static Quaternionf mulCameraRotation(Quaternionf out, Camera camera) { return out.mul(camera.rotation()); }
    static float tick(Camera camera, DeltaTracker delta) { return camera.getPartialTickTime(); }
    static ResourceLocation skin(AbstractClientPlayer player) { return player.getSkin().texture(); }
    static boolean loaded(ClientPacketListener listener) {
        var load = ((LoadStatusAccessor) listener).minecraftUe$load();
        return load != null && load.levelReady();
    }
    static Runnable compiled(ClientPacketListener listener) {
        var load = ((LoadStatusAccessor) listener).minecraftUe$load();
        return load == null ? null : ((SceneReady) load)::minecraftUe$compiled;
    }
    static boolean debugCrosshair(Minecraft mc) {
        return mc.getDebugOverlay().showDebugScreen() && !mc.showOnlyReducedInfo();
    }
    static float darkness(LivingEntity e, float tick) {
        var effect = e.getEffect(MobEffects.DARKNESS);
        return effect == null ? 0 : effect.getBlendFactor(e, tick);
    }
}
