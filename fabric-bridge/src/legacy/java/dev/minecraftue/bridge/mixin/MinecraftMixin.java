package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.pipeline.RenderTarget;
import dev.minecraftue.bridge.BridgePresentation;
import dev.minecraftue.bridge.RemoteControls;
import dev.minecraftue.bridge.RenderModeController;
import dev.minecraftue.bridge.UiCapture;
import dev.minecraftue.bridge.WorldBridge;
import net.minecraft.client.Minecraft;
import net.minecraft.client.MouseHandler;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Minecraft.class)
abstract class MinecraftMixin {
    @Unique private boolean minecraftUe$displayed;

    @Inject(method = "<init>", at = @At("RETURN"))
    private void minecraftUe$applyStartupNearRequest(CallbackInfo ci) {
        // Vanilla has applied its saved graphics preset and Quick Play has yet to start the server.
        var client = (Minecraft) (Object) this;
        BridgePresentation.start(client.getWindow().getWindow());
        WorldBridge.applyStartupNearRequest(client);
    }

    @Inject(method = "runTick", at = @At("HEAD"))
    private void minecraftUe$beginFrame(CallbackInfo ci) {
        minecraftUe$displayed = false;
        // destroy() still runs runTick(false) while the integrated server saves. Once stop() has
        // committed to exit, disconnecting UE must not begin a second, native-window handoff.
        Minecraft client = (Minecraft) (Object) this;
        if (client.isRunning()) WorldBridge.INSTANCE.beginClientFrame(client);
    }

    @Redirect(method = "runTick", at = @At(value = "INVOKE", target =
            "Lcom/mojang/blaze3d/pipeline/RenderTarget;blitToScreen(II)V"))
    private void minecraftUe$blit(RenderTarget target, int width, int height) {
        if (BridgePresentation.isHidden() || RenderModeController.INSTANCE.holdNativeSurface()) {
            RenderModeController.INSTANCE.nativeSurfaceHeld();
        } else {
            target.blitToScreen(width, height);
            minecraftUe$displayed = true;
        }
    }

    @Inject(method = "runTick", at = @At(value = "INVOKE", shift = At.Shift.AFTER,
            target = "Lcom/mojang/blaze3d/platform/Window;updateDisplay()V"))
    private void minecraftUe$present(CallbackInfo ci) {
        UiCapture.INSTANCE.afterFrameSubmit();
        if (minecraftUe$displayed) RenderModeController.INSTANCE.nativeFramePresented((Minecraft) (Object) this);
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void minecraftUe$closeBridge(CallbackInfo ci) {
        WorldBridge.INSTANCE.close();
    }

    @Inject(method = "tick", at = @At("HEAD"))
    private void minecraftUe$pollControls(CallbackInfo ci) {
        RemoteControls.INSTANCE.beforeTick((Minecraft) (Object) this);
    }

    @Inject(method = "tick", at = @At("TAIL"))
    private void minecraftUe$syncTerrain(CallbackInfo ci) {
        WorldBridge.INSTANCE.tick((Minecraft) (Object) this);
    }

    @Redirect(method = "handleKeybinds", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/MouseHandler;isMouseGrabbed()Z"))
    private boolean minecraftUe$canContinueAttack(MouseHandler mouse) {
        return mouse.isMouseGrabbed() || RemoteControls.INSTANCE.isGameplayActive();
    }
}
