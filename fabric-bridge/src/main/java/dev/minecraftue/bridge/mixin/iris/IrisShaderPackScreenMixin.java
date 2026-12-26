package dev.minecraftue.bridge.mixin.iris;

import dev.minecraftue.bridge.IrisCompat;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Pseudo
@Mixin(targets = "net.irisshaders.iris.gui.screen.ShaderPackScreen", remap = false)
abstract class IrisShaderPackScreenMixin {
    @Inject(method = "applyChanges", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$deferShaderPack(CallbackInfo ci) {
        if (IrisCompat.deferSelection(this)) {
            ci.cancel();
        }
    }
}
