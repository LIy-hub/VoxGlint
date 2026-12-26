package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.BridgePresentation;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Minecraft.class)
abstract class BridgeStartupMixin {
    @Inject(method = "showWindow", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/Minecraft;renderFrame(Z)V"))
    private void minecraftUe$startPresentation(CallbackInfo ci) {
        BridgePresentation.start(((Minecraft) (Object) this).getWindow().handle());
    }
}
