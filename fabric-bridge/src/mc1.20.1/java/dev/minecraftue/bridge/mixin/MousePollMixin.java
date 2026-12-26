package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.RemoteControls;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Minecraft.class)
abstract class MousePollMixin {
    // turnPlayer also runs from GLFW and remote events. Poll just once per frame.
    @Inject(method = "runTick", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/MouseHandler;turnPlayer()V"))
    private void minecraftUe$pollMouse(CallbackInfo ci) {
        RemoteControls.INSTANCE.beforeRenderMouse((Minecraft) (Object) this);
    }
}
