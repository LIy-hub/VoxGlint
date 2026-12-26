package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.BridgeFrame;
import dev.minecraftue.bridge.DhLodBackground;
import dev.minecraftue.bridge.WorldBridge;
import net.minecraft.client.Camera;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.extract.LevelExtractor;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(GameRenderer.class)
abstract class FrameVersionMixin {
    @Inject(method = "extractCamera", at = @At("RETURN"))
    private void minecraftUe$snapshotEnvironment(DeltaTracker delta, float partialTick, CallbackInfo ci) {
        GameRenderer renderer = (GameRenderer) (Object) this;
        WorldBridge.INSTANCE.captureEnvironment(Minecraft.getInstance(), renderer.mainCamera(),
                renderer.gameRenderState().levelRenderState.cameraRenderState, partialTick);
    }

    @Redirect(method = "extract", at = @At(value = "INVOKE", target =
            "Lnet/minecraft/client/renderer/extract/LevelExtractor;extract(Lnet/minecraft/client/DeltaTracker;Lnet/minecraft/client/Camera;F)V"))
    private void minecraftUe$extractWorld(LevelExtractor extractor, DeltaTracker delta, Camera camera, float partialTick) {
        if (!((BridgeFrame) this).minecraftUe$guiOnly()) {
            extractor.extract(delta, camera, partialTick);
        } else {
            // Player state moved into LevelExtractor in 26.3. Keep this part even when skipping terrain.
            var level = ((GameRenderer) (Object) this).gameRenderState().levelRenderState;
            level.worldPartialTicks = partialTick;
            ((LevelExtractorAccessor) extractor).minecraftUe$extractPlayer(camera, delta, partialTick, level.playerRenderState);
            var hands = level.playerRenderState.firstPersonHandsAndItems;
            WorldBridge.INSTANCE.updateHandEquip(hands.mainHandHeight, hands.offHandHeight);
        }
    }

    @Inject(method = "render", at = @At("HEAD"))
    private void minecraftUe$renderWorld(CallbackInfo ci) {
        if (!((BridgeFrame) this).minecraftUe$guiOnly()) return;
        DhLodBackground.update(Minecraft.getInstance().level);
        ((GameRenderer) (Object) this).gameRenderState().shouldRenderLevel = false;
    }
}
