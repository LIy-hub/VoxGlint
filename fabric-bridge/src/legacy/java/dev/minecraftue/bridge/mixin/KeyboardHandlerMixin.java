package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.FarTerrainControls;
import dev.minecraftue.bridge.RemoteControls;
import dev.minecraftue.bridge.RemoteKeyboard;
import dev.minecraftue.bridge.RenderModeController;
import net.minecraft.client.KeyboardHandler;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.gen.Invoker;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

import static org.lwjgl.glfw.GLFW.*;

@Mixin(KeyboardHandler.class)
abstract class KeyboardHandlerMixin implements RemoteKeyboard {
    @Shadow @Final private Minecraft minecraft;
    @Shadow private long debugCrashKeyTime;
    @Shadow private boolean handledDebugKey;
    @Unique private boolean minecraftUe$remoteEvent;

    @Invoker("keyPress")
    protected abstract void minecraftUe$vanillaKey(long window, int key, int scan, int action, int flags);

    @Invoker("charTyped")
    protected abstract void minecraftUe$vanillaCharacter(long window, int codepoint, int modifiers);

    @Override
    public void minecraftUe$key(long window, int action, int key, int scan, int flags) {
        minecraftUe$remoteEvent = true;
        try {
            minecraftUe$vanillaKey(window, key, scan, action, flags);
        } finally {
            minecraftUe$remoteEvent = false;
        }
    }

    @Override
    public void minecraftUe$character(long window, int codepoint) {
        minecraftUe$remoteEvent = true;
        try {
            minecraftUe$vanillaCharacter(window, codepoint, 0);
        } finally {
            minecraftUe$remoteEvent = false;
        }
    }

    @Inject(method = "keyPress", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$beforeKey(long window, int key, int scan, int action, int flags, CallbackInfo ci) {
        var mode = RenderModeController.INSTANCE;
        if (!minecraftUe$remoteEvent && (mode.consumeCancelKey(minecraft, window, key, action)
                || mode.blocksNativeInput())) {
            ci.cancel();
        } else if (window == minecraft.getWindow().getWindow()) {
            RemoteControls.INSTANCE.returnToMinecraft(minecraft);
            if (FarTerrainControls.handleKey(minecraft, action, key, (flags & GLFW_MOD_CONTROL) != 0,
                    (flags & GLFW_MOD_SHIFT) != 0, (flags & GLFW_MOD_ALT) != 0, (flags & GLFW_MOD_SUPER) != 0)) {
                ci.cancel();
            }
        }
    }

    @Inject(method = "charTyped", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$beforeCharacter(long window, int codepoint, int modifiers, CallbackInfo ci) {
        if (!minecraftUe$remoteEvent && RenderModeController.INSTANCE.blocksNativeInput()) {
            ci.cancel();
        }
    }

    @Override
    public void minecraftUe$resetDebugKeys() {
        debugCrashKeyTime = -1;
        handledDebugKey = false;
    }
}
