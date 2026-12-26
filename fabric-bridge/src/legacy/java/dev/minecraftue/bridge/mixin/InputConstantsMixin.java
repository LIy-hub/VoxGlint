package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.platform.InputConstants;
import dev.minecraftue.bridge.RemoteControls;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(InputConstants.class)
abstract class InputConstantsMixin {
    @Inject(method = "isKeyDown", at = @At("HEAD"), cancellable = true)
    private static void minecraftUe$bridgeKeyDown(long window, int key, CallbackInfoReturnable<Boolean> cir) {
        Minecraft mc = Minecraft.getInstance();
        if (mc == null || mc.getWindow() == null || mc.getWindow().getWindow() != window) return;
        Boolean pressed = RemoteControls.INSTANCE.keyDown(mc.getWindow(), key);
        if (pressed != null) {
            cir.setReturnValue(pressed);
        }
    }
}
