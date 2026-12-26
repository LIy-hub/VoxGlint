package dev.minecraftue.bridge.mixin;

import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vertex.PoseStack;
import dev.minecraftue.bridge.FramePublisher;
import dev.minecraftue.bridge.McFrameTime;
import dev.minecraftue.bridge.LegacyCamera;
import dev.minecraftue.bridge.LegacyFrame;
import dev.minecraftue.bridge.UiCapture;
import dev.minecraftue.bridge.WorldBridge;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.FogRenderer;
import net.minecraft.client.renderer.GameRenderer;
import org.joml.Matrix4f;
import org.lwjgl.opengl.GL11;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(GameRenderer.class)
abstract class GameRendererMixin implements LegacyFrame.Renderer {
    @Shadow @Final private Minecraft minecraft;
    @Shadow private double getFov(Camera camera, float tick, boolean world) { throw new AssertionError(); }
    @Shadow private void bobHurt(PoseStack pose, float tick) { throw new AssertionError(); }
    @Shadow private void bobView(PoseStack pose, float tick) { throw new AssertionError(); }

    @Unique private boolean minecraftUe$guiOnly;
    @Unique private final FramePublisher minecraftUe$publisher = new FramePublisher();

    @Inject(method = "render", at = @At("HEAD"))
    private void minecraftUe$begin(CallbackInfo ci, @Local(argsOnly = true) boolean renderLevel) {
        var bridge = WorldBridge.INSTANCE;
        bridge.beginVisualEffectsFrame();
        minecraftUe$guiOnly = bridge.beginRenderFrame(minecraft, renderLevel);
        if (!minecraftUe$guiOnly) bridge.clearVisualEffectsIfConnected();
    }

    @Redirect(method = "render", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/Minecraft;isWindowActive()Z"))
    private boolean minecraftUe$active(Minecraft client) {
        return client.isWindowActive() || WorldBridge.INSTANCE.suppressInactiveWindowPause(client);
    }

    @Override public boolean minecraftUe$guiOnly() { return minecraftUe$guiOnly; }

    @Override
    public void minecraftUe$capture(Camera camera, GameRenderer renderer, Matrix4f view, McFrameTime delta) {
        float tick = delta.running();
        if (minecraftUe$guiOnly) {
            FogRenderer.setupColor(camera, tick, minecraft.level, minecraft.options.getEffectiveRenderDistance(),
                    renderer.getDarkenWorldAmount(tick));
        }

        // The vanilla projection already contains hurt tilt, view bob and portal distortion.
        // Transmit a clean projection, then publish these effects through the shared visual frame.
        var state = new LegacyCamera(camera, renderer, view, renderer.getProjectionMatrix(getFov(camera, tick, true)),
                (float) getFov(camera, tick, false), delta.camera());
        var bridge = WorldBridge.INSTANCE;
        bridge.captureCamera(camera, state, delta.camera());
        bridge.captureEnvironment(minecraft, camera, state, tick);
        if (!minecraftUe$guiOnly) return;

        var options = minecraft.options;
        var frame = new LegacyFrame(state, options.getCameraType().isFirstPerson(), options.hideGui,
                options.screenEffectScale().get().floatValue(), -1);
        minecraftUe$publisher.publish(minecraft, renderer, frame, delta, pose -> {
            bobHurt(pose, delta.camera());
            if (options.bobView().get()) bobView(pose, delta.camera());
        });
    }

    @Inject(method = "renderItemInHand", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$hand(CallbackInfo ci) {
        if (minecraftUe$guiOnly) ci.cancel();
    }

    @Inject(method = "render", at = @At(value = "INVOKE", target =
            "Lcom/mojang/blaze3d/systems/RenderSystem;setProjectionMatrix(Lorg/joml/Matrix4f;Lcom/mojang/blaze3d/vertex/VertexSorting;)V"))
    private void minecraftUe$transparentUi(CallbackInfo ci) {
        if (minecraftUe$guiOnly) {
            RenderSystem.colorMask(true, true, true, true);
            RenderSystem.clearColor(0, 0, 0, 0);
            RenderSystem.clear(GL11.GL_COLOR_BUFFER_BIT, Minecraft.ON_OSX);
        }
    }

    @Inject(method = "renderConfusionOverlay", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$confusion(CallbackInfo ci) {
        if (minecraftUe$guiOnly) ci.cancel();
    }

    @Inject(method = "render", at = @At("RETURN"))
    private void minecraftUe$readUi(CallbackInfo ci) {
        if (!minecraft.noRender) UiCapture.INSTANCE.capture(minecraft.getMainRenderTarget());
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void minecraftUe$close(CallbackInfo ci) { UiCapture.INSTANCE.close(); }
}
