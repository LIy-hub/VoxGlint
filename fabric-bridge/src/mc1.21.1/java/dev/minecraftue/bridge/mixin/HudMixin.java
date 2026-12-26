package dev.minecraftue.bridge.mixin;

import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.blaze3d.platform.GlStateManager;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.minecraftue.bridge.WorldBridge;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.Gui;
import net.minecraft.client.gui.GuiGraphics;
import net.minecraft.world.entity.Entity;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Gui.class)
abstract class HudMixin {

    @Inject(method = "render", at = @At("TAIL"))
    private void minecraftUe$drawOutputFps(CallbackInfo ci, @Local(argsOnly = true) GuiGraphics graphics) {
        if (Minecraft.getInstance().options.hideGui) {
            return;
        }
        float fps = WorldBridge.INSTANCE.outputFps();
        if (fps < 0) {
            return;
        }
        var font = Minecraft.getInstance().font;
        String label = fps == 0 ? "UE FPS: --" : "UE FPS: " + Math.round(fps);
        int margin = 6;
        graphics.drawString(font, label, Math.max(0, graphics.guiWidth() - font.width(label) - margin),
                Math.max(0, graphics.guiHeight() - font.lineHeight - margin), 0xffffffff, true);
    }

    @Redirect(method = "renderCrosshair", at = @At(value = "INVOKE", target =
            "Lcom/mojang/blaze3d/systems/RenderSystem;blendFuncSeparate(Lcom/mojang/blaze3d/platform/GlStateManager$SourceFactor;Lcom/mojang/blaze3d/platform/GlStateManager$DestFactor;Lcom/mojang/blaze3d/platform/GlStateManager$SourceFactor;Lcom/mojang/blaze3d/platform/GlStateManager$DestFactor;)V"))
    private void minecraftUe$crosshair(GlStateManager.SourceFactor src, GlStateManager.DestFactor dest,
                                       GlStateManager.SourceFactor srcAlpha, GlStateManager.DestFactor destAlpha) {
        if (WorldBridge.INSTANCE.isSceneBridged()) RenderSystem.defaultBlendFunc();
        else RenderSystem.blendFuncSeparate(src, dest, srcAlpha, destAlpha);
    }

    @Redirect(method = "renderCrosshair", at = @At(value = "INVOKE", target =
            "Lcom/mojang/blaze3d/systems/RenderSystem;renderCrosshair(I)V"))
    private void minecraftUe$debugCrosshair(int size) {
        if (!WorldBridge.INSTANCE.isSceneBridged() || !WorldBridge.INSTANCE.supportsScreenEffects()) {
            RenderSystem.renderCrosshair(size);
        }
    }

    @Inject(method = "renderVignette", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$suppressVignette(GuiGraphics graphics, Entity cameraEntity, CallbackInfo ci) {
        if (WorldBridge.INSTANCE.isSceneBridged() && WorldBridge.INSTANCE.supportsScreenEffects()) {
            ci.cancel();
        }
    }
}
