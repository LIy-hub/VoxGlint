package dev.minecraftue.bridge.mixin.lod;

import dev.minecraftue.bridge.ExternalLodHooks;
import dev.minecraftue.bridge.VoxyModelSnapshots;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Pseudo
@Mixin(targets = "me.cortex.voxy.client.core.VoxyRenderSystem", remap = false)
abstract class VoxyDrawMixin {
    @Inject(method = "<init>", at = @At("RETURN"), require = 1)
    private void voxGlint$bindModelOwner(CallbackInfo ci) {
        VoxyModelSnapshots.bindRenderer(this);
    }

    @Inject(method = "renderOpaque", at = @At("HEAD"), cancellable = true)
    private void voxGlint$skipNativeDraw(CallbackInfo ci) {
        if (!ExternalLodHooks.skipVoxyDraw()) return;
        ExternalLodHooks.drainVoxyUploads();
        ci.cancel();
    }
}
