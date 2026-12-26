package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.platform.DisplayData;
import com.mojang.blaze3d.platform.Window;
import dev.minecraftue.bridge.BridgePresentation;
import dev.minecraftue.bridge.NativeWindowMode;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Window.class)
abstract class WindowMixin implements NativeWindowMode {
    @Shadow private boolean fullscreen;
    @Shadow private boolean actuallyFullscreen;
    @Shadow private int windowedX;
    @Shadow private int windowedY;
    @Shadow private int windowedWidth;
    @Shadow private int windowedHeight;
    @Shadow public abstract long handle();
    @Shadow private void setMode() { throw new AssertionError(); }
    @Unique private boolean minecraftUe$startupFullscreen;
    @Unique private boolean minecraftUe$nativeFullscreen;
    @Unique private boolean minecraftUe$restoring;

    @Redirect(method = "<init>", at = @At(value = "INVOKE",
            target = "Lcom/mojang/blaze3d/platform/DisplayData;isFullscreen()Z"))
    private boolean minecraftUe$createWindowed(DisplayData display) {
        minecraftUe$startupFullscreen = display.isFullscreen();
        return !BridgePresentation.legacySingleWindow() && !BridgePresentation.isHidden() && minecraftUe$startupFullscreen;
    }

    @Inject(method = "<init>", at = @At("RETURN"))
    private void minecraftUe$restoreStartupPreference(CallbackInfo ci) {
        minecraftUe$nativeFullscreen = actuallyFullscreen;
        if (BridgePresentation.legacySingleWindow() || BridgePresentation.isHidden()) {
            fullscreen = minecraftUe$startupFullscreen;
        }
    }

    @Inject(method = "setMode", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$keepHiddenWindowWindowed(CallbackInfo ci) {
        if (BridgePresentation.isHidden() && !minecraftUe$restoring) {
            ci.cancel();
        }
    }

    @Inject(method = "setMode", at = @At("RETURN"))
    private void minecraftUe$rememberNativeMode(CallbackInfo ci) {
        minecraftUe$nativeFullscreen = fullscreen;
    }

    @Override
    public void minecraftUe$syncNativeFullscreen(boolean nativeFullscreen) {
        if (minecraftUe$nativeFullscreen != nativeFullscreen) {
            boolean requestedFullscreen = fullscreen;
            fullscreen = nativeFullscreen;
            minecraftUe$restoring = true;
            try {
                setMode();
            } finally {
                minecraftUe$restoring = false;
                fullscreen = requestedFullscreen;
            }
        }
        actuallyFullscreen = fullscreen;
    }

    @Override
    public Bounds minecraftUe$windowedBounds() {
        return new Bounds(windowedX, windowedY, windowedWidth, windowedHeight);
    }
}
