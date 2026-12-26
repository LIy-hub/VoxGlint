package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.vertex.PoseStack;
import dev.minecraftue.bridge.BridgeFrame;
import dev.minecraftue.bridge.FramePublisher;
import dev.minecraftue.bridge.McFrameTime;
import dev.minecraftue.bridge.UiCapture;
import dev.minecraftue.bridge.WorldBridge;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.LightmapRenderStateExtractor;
import net.minecraft.client.renderer.state.LightmapRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;


@Mixin(GameRenderer.class)
abstract class GameRendererMixin implements BridgeFrame {
    @Shadow @Final private Minecraft minecraft;
    @Shadow @Final private RenderTarget mainRenderTarget;
    @Shadow protected abstract void bobHurt(CameraRenderState camera, PoseStack pose);
    @Shadow protected abstract void bobView(CameraRenderState camera, PoseStack pose);
    @Unique private boolean minecraftUe$guiOnly;
    @Unique private final FramePublisher minecraftUe$publisher = new FramePublisher();

    @Inject(method = "extract", at = @At("HEAD"))
    private void minecraftUe$beginFrame(DeltaTracker delta, boolean renderLevel, CallbackInfo ci) {
        WorldBridge.INSTANCE.beginVisualEffectsFrame();
        // Use one decision for extraction and rendering even if the socket drops mid-frame.
        minecraftUe$guiOnly = WorldBridge.INSTANCE.beginRenderFrame(minecraft, renderLevel);
    }

    @Override
    public boolean minecraftUe$guiOnly() { return minecraftUe$guiOnly; }

    @Inject(method = "extract", at = @At("TAIL"))
    private void minecraftUe$snapshotDynamicEntities(DeltaTracker delta, boolean renderLevel, CallbackInfo ci) {
        if (!minecraftUe$guiOnly) {
            WorldBridge.INSTANCE.clearVisualEffectsIfConnected();
            return;
        }
        GameRenderer renderer = (GameRenderer) (Object) this;
        var state = renderer.gameRenderState();
        var cameraState = state.levelRenderState.cameraRenderState;
        minecraftUe$publisher.publish(minecraft, renderer, state, McFrameTime.sample(renderer, delta), pose -> {
            bobHurt(cameraState, pose);
            if (state.optionsRenderState.bobView) bobView(cameraState, pose);
        });
    }

    @Redirect(method = "extract", at = @At(value = "INVOKE", target =
            "Lnet/minecraft/client/renderer/LightmapRenderStateExtractor;extract(Lnet/minecraft/client/renderer/state/LightmapRenderState;F)V"))
    private void minecraftUe$extractWorldLight(LightmapRenderStateExtractor extractor, LightmapRenderState state, float delta) {
        if (!minecraftUe$guiOnly) {
            extractor.extract(state, delta);
        }
    }

    @Inject(method = "processBlurEffect", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$skipSceneBlur(CallbackInfo ci) {
        if (minecraftUe$guiOnly) {
            // The scene lives in UE. MC still draws the menu's translucent dimming layer.
            GameRenderer renderer = (GameRenderer) (Object) this;
            WorldBridge.INSTANCE.updateMenuBlurAndRepublish(
                    (float) renderer.gameRenderState().optionsRenderState.menuBackgroundBlurriness);
            ci.cancel();
        }
    }

    @Inject(method = "render", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/gui/render/GuiRenderer;render()V", shift = At.Shift.AFTER))
    private void minecraftUe$readUi(CallbackInfo ci) {
        UiCapture.INSTANCE.capture(mainRenderTarget);
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void minecraftUe$closeCapture(CallbackInfo ci) {
        UiCapture.INSTANCE.close();
    }
}
