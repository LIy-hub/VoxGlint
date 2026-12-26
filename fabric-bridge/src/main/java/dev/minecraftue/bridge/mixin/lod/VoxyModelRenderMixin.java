package dev.minecraftue.bridge.mixin.lod;

import dev.minecraftue.bridge.VoxyModelSnapshots;
import dev.minecraftue.bridge.WorldBridge;
import net.minecraft.client.renderer.GameRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(GameRenderer.class)
abstract class VoxyModelRenderMixin {
    @Inject(method = "render", at = @At("TAIL"))
    private void voxGlint$maintainNativeModels(CallbackInfo ci) {
        VoxyModelSnapshots.maintainNativeUploads(WorldBridge.INSTANCE.isSceneBridged());
    }
}
