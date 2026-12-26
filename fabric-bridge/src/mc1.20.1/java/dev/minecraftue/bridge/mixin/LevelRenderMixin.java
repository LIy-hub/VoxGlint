package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.vertex.PoseStack;
import dev.minecraftue.bridge.LegacyFrame;
import dev.minecraftue.bridge.McFrameTime;
import net.minecraft.client.Camera;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.LightTexture;
import org.joml.Matrix4f;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Redirect;

@Mixin(GameRenderer.class)
abstract class LevelRenderMixin {
    @Redirect(method = "renderLevel", at = @At(value = "INVOKE", target =
            "Lnet/minecraft/client/renderer/LevelRenderer;renderLevel(Lcom/mojang/blaze3d/vertex/PoseStack;FJZLnet/minecraft/client/Camera;Lnet/minecraft/client/renderer/GameRenderer;Lnet/minecraft/client/renderer/LightTexture;Lorg/joml/Matrix4f;)V"))
    private void minecraftUe$renderWorld(LevelRenderer level, PoseStack view, float tick, long deadline, boolean outline,
                                         Camera camera, GameRenderer renderer, LightTexture lights, Matrix4f projection) {
        var capture = (LegacyFrame.Renderer) renderer;
        if (!capture.minecraftUe$guiOnly()) {
            level.renderLevel(view, tick, deadline, outline, camera, renderer, lights, projection);
        }
        capture.minecraftUe$capture(camera, renderer, view.last().pose(), new McFrameTime(tick));
    }
}
