package dev.minecraftue.bridge.mixin.lod;

import dev.minecraftue.bridge.VoxyModelSnapshots;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Pseudo
@Mixin(targets = "me.cortex.voxy.client.core.model.ModelBakerySubsystem", remap = false)
abstract class VoxyModelBakeryMixin {
    @Inject(method = "shutdown()V", at = @At("HEAD"), require = 1)
    private void voxGlint$unbindModelBakery(CallbackInfo ci) {
        VoxyModelSnapshots.unbindBakery(this);
    }
}
