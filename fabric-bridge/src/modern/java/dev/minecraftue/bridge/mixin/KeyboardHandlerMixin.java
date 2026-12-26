package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.FarTerrainControls;
import dev.minecraftue.bridge.RemoteControls;
import dev.minecraftue.bridge.RemoteKeyboard;
import dev.minecraftue.bridge.RenderModeController;
import net.minecraft.client.KeyboardHandler;
import net.minecraft.client.Minecraft;
import net.minecraft.client.input.CharacterEvent;
import net.minecraft.client.input.KeyEvent;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.gen.Invoker;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(KeyboardHandler.class)
abstract class KeyboardHandlerMixin implements RemoteKeyboard {
    @Shadow @Final private Minecraft minecraft;
    @Shadow private long debugCrashKeyTime;
    @Shadow private boolean usedDebugKeyAsModifier;
    @Unique private boolean minecraftUe$remoteEvent;

    @Invoker("keyPress")
    protected abstract void minecraftUe$vanillaKey(long window, int action, KeyEvent event);

    @Invoker("charTyped")
    protected abstract void minecraftUe$vanillaCharacter(long window, CharacterEvent event);

    @Override
    public void minecraftUe$key(long window, int action, KeyEvent event) {
        minecraftUe$remoteEvent = true;
        try {
            minecraftUe$vanillaKey(window, action, event);
        } finally {
            minecraftUe$remoteEvent = false;
        }
    }

    @Override
    public void minecraftUe$character(long window, int codepoint) {
        minecraftUe$remoteEvent = true;
        try {
            minecraftUe$vanillaCharacter(window, new CharacterEvent(codepoint));
        } finally {
            minecraftUe$remoteEvent = false;
        }
    }

    @Inject(method = "keyPress", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$beforeKey(long window, int action, KeyEvent event, CallbackInfo ci) {
        var mode = RenderModeController.INSTANCE;
        if (!minecraftUe$remoteEvent && (mode.consumeCancelKey(minecraft, window, event.key(), action)
                || mode.blocksNativeInput())) {
            ci.cancel();
        } else if (window == minecraft.getWindow().handle()) {
            RemoteControls.INSTANCE.returnToMinecraft(minecraft);
            if (FarTerrainControls.handleKey(minecraft, action, event.key(), event.hasControlDown(),
                    event.hasShiftDown(), event.hasAltDown(), (event.modifiers() & com.mojang.blaze3d.platform.InputConstants.MOD_SUPER) != 0)) {
                ci.cancel();
            }
        }
    }

    @Inject(method = "charTyped", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$beforeCharacter(long window, CharacterEvent event, CallbackInfo ci) {
        if (!minecraftUe$remoteEvent && RenderModeController.INSTANCE.blocksNativeInput()) {
            ci.cancel();
        }
    }

    @Override
    public void minecraftUe$resetDebugKeys() {
        debugCrashKeyTime = -1;
        usedDebugKeyAsModifier = false;
    }
}
