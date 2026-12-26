package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.BridgePresentation;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Redirect;

@Mixin(Minecraft.class)
abstract class BridgeStartupMixin {
    @Redirect(method = "<init>", at = @At(value = "INVOKE", target = "Lorg/lwjgl/glfw/GLFW;glfwShowWindow(J)V"))
    private void minecraftUe$startPresentation(long window) {
        BridgePresentation.start(window);
    }
}
