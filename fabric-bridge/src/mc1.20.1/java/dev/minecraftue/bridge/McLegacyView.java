package dev.minecraftue.bridge;

import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.ReceivingLevelScreen;
import net.minecraft.client.multiplayer.ClientPacketListener;
import net.minecraft.client.player.AbstractClientPlayer;
import net.minecraft.resources.ResourceLocation;
import net.minecraft.world.effect.MobEffects;
import net.minecraft.world.entity.LivingEntity;
import org.joml.Quaternionf;

abstract class McLegacyView {
    static Quaternionf mulCameraRotation(Quaternionf out, Camera camera) {
        // 1.20.1 rotates +Z forward and +X left. Convert the local axes to -Z forward
        // and +X right with a half-turn about local Y, preserving pitch and camera effects.
        return out.mul(camera.rotation()).mul(0, 1, 0, 0);
    }
    static ResourceLocation skin(AbstractClientPlayer player) { return player.getSkinTextureLocation(); }
    static boolean loaded(ClientPacketListener listener) {
        return !(Minecraft.getInstance().screen instanceof ReceivingLevelScreen);
    }
    static Runnable compiled(ClientPacketListener listener) {
        // The loading screen itself owns the gate in 1.20.1. Bind only the current instance.
        return Minecraft.getInstance().screen instanceof ReceivingLevelScreen screen
                ? ((SceneReady) screen)::minecraftUe$compiled : null;
    }
    static boolean debugCrosshair(Minecraft mc) {
        return mc.options.renderDebug && !mc.showOnlyReducedInfo();
    }
    static float darkness(LivingEntity e, float tick) {
        var effect = e.getEffect(MobEffects.DARKNESS);
        if (effect == null) return 0;
        var factor = effect.getFactorData();
        return factor.isEmpty() ? 0 : factor.get().getFactor(e, tick);
    }
}
