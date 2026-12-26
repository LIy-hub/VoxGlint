package dev.minecraftue.bridge.mixin.iris;

import dev.minecraftue.bridge.IrisCompat;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Pseudo
@Mixin(targets = "net.irisshaders.iris.apiimpl.IrisApiV0ConfigImpl", remap = false)
abstract class IrisConfigApiMixin {
    @Inject(method = "setShadersEnabledAndApply", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$deferEnable(boolean enabled, CallbackInfo ci) {
        if (enabled && IrisCompat.deferEnable()) {
            ci.cancel();
        }
    }
}
