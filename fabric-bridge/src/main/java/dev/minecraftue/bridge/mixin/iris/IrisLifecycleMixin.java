package dev.minecraftue.bridge.mixin.iris;

import dev.minecraftue.bridge.IrisCompat;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Pseudo
@Mixin(targets = "net.irisshaders.iris.Iris", remap = false)
abstract class IrisLifecycleMixin {
    @Inject(method = "toggleShaders", at = @At("HEAD"), cancellable = true)
    private static void minecraftUe$deferToggle(Minecraft minecraft, boolean enabled, CallbackInfo ci) {
        if (enabled && IrisCompat.deferEnable()) {
            ci.cancel();
        }
    }

    @Inject(method = "loadShaderpack", at = @At("HEAD"), cancellable = true)
    private static void minecraftUe$deferReload(CallbackInfo ci) {
        if (IrisCompat.deferConfigReload()) {
            ci.cancel();
        }
    }
}
