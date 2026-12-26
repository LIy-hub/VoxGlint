package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import dev.minecraftue.bridge.WorldBridge;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.Hud;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.world.entity.Entity;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Hud.class)
abstract class HudMixin {
    @Shadow public abstract boolean isHidden();

    @Inject(method = "extractRenderState", at = @At("TAIL"))
    private void minecraftUe$drawOutputFps(GuiGraphicsExtractor graphics, DeltaTracker delta, CallbackInfo ci) {
        if (isHidden()) {
            return;
        }
        float fps = WorldBridge.INSTANCE.outputFps();
        if (fps < 0) {
            return;
        }
        var font = Minecraft.getInstance().font;
        String label = fps == 0 ? "UE FPS: --" : "UE FPS: " + Math.round(fps);
        int margin = 6;
        graphics.text(font, label, Math.max(0, graphics.guiWidth() - font.width(label) - margin),
                Math.max(0, graphics.guiHeight() - font.lineHeight - margin), 0xffffffff, true);
    }

    @Redirect(method = "extractCrosshair", at = @At(value = "FIELD",
            target = "Lnet/minecraft/client/renderer/RenderPipelines;CROSSHAIR:Lcom/mojang/blaze3d/pipeline/RenderPipeline;"))
    private RenderPipeline minecraftUe$crosshairOverTransparentBackground() {
        // The original inverse-color blend requires the scene as its destination.
        return WorldBridge.INSTANCE.isSceneBridged() ? RenderPipelines.GUI_TEXTURED : RenderPipelines.CROSSHAIR;
    }

    @Inject(method = "extractVignette", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$suppressVignette(GuiGraphicsExtractor graphics, Entity cameraEntity, CallbackInfo ci) {
        if (WorldBridge.INSTANCE.isSceneBridged() && WorldBridge.INSTANCE.supportsScreenEffects()) {
            ci.cancel();
        }
    }

    @Inject(method = "extractConfusionOverlay", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$suppressConfusionOverlay(GuiGraphicsExtractor graphics, float strength, CallbackInfo ci) {
        if (WorldBridge.INSTANCE.isSceneBridged()) {
            ci.cancel();
        }
    }
}
