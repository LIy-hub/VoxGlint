package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.platform.Window;
import com.mojang.blaze3d.platform.WindowEventHandler;
import dev.minecraftue.bridge.BridgePresentation;
import dev.minecraftue.bridge.NativeWindowMode;
import org.lwjgl.sdl.SDLVideo;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.ModifyArg;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Window.class)
abstract class WindowMixin implements NativeWindowMode {
    @Shadow private boolean fullscreenRequested;
    @Shadow private boolean fullscreen;
    @Shadow private int windowedX;
    @Shadow private int windowedY;
    @Shadow private int windowedWidth;
    @Shadow private int windowedHeight;
    @Shadow private void setMode() { throw new AssertionError(); }
    @Unique private boolean minecraftUe$restoring;

    @ModifyArg(method = "createWindow", at = @At(value = "INVOKE",
            target = "Lcom/mojang/renderpearl/api/device/GpuBackend;createWindow(Ljava/lang/String;IIJ)J"), index = 3)
    private long minecraftUe$startHidden(long flags) {
        return BridgePresentation.isHidden() ? flags | SDLVideo.SDL_WINDOW_HIDDEN : flags;
    }

    @Inject(method = {"setMode", "updateFullscreenIfChanged"}, at = @At("HEAD"), cancellable = true)
    private void minecraftUe$keepHiddenWindowWindowed(CallbackInfo ci) {
        if (!minecraftUe$restoring && BridgePresentation.isHidden()) ci.cancel();
    }

    // A temporary switch for handoff must not overwrite the user's options.fullscreen setting.
    @Redirect(method = "updateFullscreenState", at = @At(value = "INVOKE",
            target = "Lcom/mojang/blaze3d/platform/WindowEventHandler;fullscreenStateChanged(Z)V"))
    private void minecraftUe$fullscreenChanged(WindowEventHandler handler, boolean value) {
        if (!minecraftUe$restoring && !BridgePresentation.isHidden()) handler.fullscreenStateChanged(value);
    }

    @Override
    public void minecraftUe$syncNativeFullscreen(boolean value) {
        if (fullscreen == value) return;
        boolean requested = fullscreenRequested;
        minecraftUe$restoring = true;
        fullscreenRequested = value;
        try {
            setMode();
        } finally {
            fullscreenRequested = requested;
            minecraftUe$restoring = false;
        }
    }

    @Override
    public Bounds minecraftUe$windowedBounds() {
        return new Bounds(windowedX, windowedY, windowedWidth, windowedHeight);
    }
}
