package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.LegacyFrame;
import dev.minecraftue.bridge.McFrameTime;
import dev.minecraftue.bridge.WorldBridge;
import net.minecraft.client.Camera;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.LightTexture;
import org.joml.Matrix4f;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(GameRenderer.class)
abstract class LevelRenderMixin {
    @Redirect(method = "renderLevel", at = @At(value = "INVOKE", target =
            "Lnet/minecraft/client/renderer/LevelRenderer;renderLevel(Lnet/minecraft/client/DeltaTracker;ZLnet/minecraft/client/Camera;Lnet/minecraft/client/renderer/GameRenderer;Lnet/minecraft/client/renderer/LightTexture;Lorg/joml/Matrix4f;Lorg/joml/Matrix4f;)V"))
    private void minecraftUe$renderWorld(LevelRenderer level, DeltaTracker delta, boolean outline, Camera camera,
                                         GameRenderer renderer, LightTexture lights, Matrix4f view, Matrix4f projection) {
        var capture = (LegacyFrame.Renderer) renderer;
        if (!capture.minecraftUe$guiOnly()) {
            level.renderLevel(delta, outline, camera, renderer, lights, view, projection);
        }
        capture.minecraftUe$capture(camera, renderer, view, McFrameTime.sample(renderer, delta));
    }

    @Inject(method = "processBlurEffect", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$menuBlur(CallbackInfo ci) {
        if (((LegacyFrame.Renderer) this).minecraftUe$guiOnly()) {
            WorldBridge.INSTANCE.updateMenuBlurAndRepublish(Minecraft.getInstance().options.getMenuBackgroundBlurriness());
            ci.cancel();
        }
    }
}
