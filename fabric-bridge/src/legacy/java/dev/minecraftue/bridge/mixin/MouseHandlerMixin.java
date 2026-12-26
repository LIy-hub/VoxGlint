package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.platform.InputConstants;
import dev.minecraftue.bridge.RemoteControls;
import dev.minecraftue.bridge.RemoteMouse;
import dev.minecraftue.bridge.RenderModeController;
import dev.minecraftue.bridge.SodiumCompat;
import net.minecraft.client.Minecraft;
import net.minecraft.client.MouseHandler;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.inventory.AbstractContainerScreen;
import net.minecraft.util.SmoothDouble;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.gen.Invoker;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(MouseHandler.class)
abstract class MouseHandlerMixin implements RemoteMouse {
    @Shadow @Final private Minecraft minecraft;
    @Shadow @Final private SmoothDouble smoothTurnX;
    @Shadow @Final private SmoothDouble smoothTurnY;
    @Shadow private double xpos;
    @Shadow private double ypos;
    @Shadow private int activeButton;
    @Shadow private boolean isLeftPressed;
    @Shadow private boolean isMiddlePressed;
    @Shadow private boolean isRightPressed;
    @Unique private boolean minecraftUe$remoteEvent;

    @Invoker("onPress")
    protected abstract void minecraftUe$vanillaButton(long window, int button, int action, int modifiers);

    @Invoker("onScroll")
    protected abstract void minecraftUe$vanillaScroll(long window, double horizontal, double vertical);

    @Inject(method = "onMove", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$keepRemotePointer(CallbackInfo ci) {
        if (RenderModeController.INSTANCE.blocksNativeInput() || RemoteControls.INSTANCE.ownsPointer(minecraft)) {
            ci.cancel();
        }
    }

    @Inject(method = "onPress", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$beforeButton(long window, int button, int action, int modifiers, CallbackInfo ci) {
        if (!minecraftUe$remoteEvent) {
            if (RenderModeController.INSTANCE.blocksNativeInput()) {
                ci.cancel();
                return;
            } else {
                RemoteControls.INSTANCE.returnToMinecraft(minecraft);
            }
        }
        if (action == InputConstants.PRESS && button == InputConstants.MOUSE_BUTTON_LEFT) {
            Screen screen = minecraft.screen;
            if (screen != null && SodiumCompat.isSodiumVideoScreen(screen)) {
                double sx = (xpos) * minecraft.getWindow().getGuiScaledWidth() / minecraft.getWindow().getScreenWidth();
                double sy = (ypos) * minecraft.getWindow().getGuiScaledHeight() / minecraft.getWindow().getScreenHeight();
                if (SodiumCompat.handleMouseClick(screen, sx, sy, button)) {
                    ci.cancel();
                }
            }
        }
    }

    @Redirect(method = "onPress", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/MouseHandler;grabMouse()V"))
    private void minecraftUe$grabNativeMouse(MouseHandler handler) {
        if (!minecraftUe$remoteEvent) {
            handler.grabMouse();
        }
    }

    @Inject(method = "onScroll", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$beforeScroll(long window, double horizontal, double vertical, CallbackInfo ci) {
        if (!minecraftUe$remoteEvent && RenderModeController.INSTANCE.blocksNativeInput()) {
            ci.cancel();
        }
    }

    @Override
    public void minecraftUe$resetSmoothing() {
        smoothTurnX.reset();
        smoothTurnY.reset();
    }

    @Override
    public void minecraftUe$moveInScreen(double normalizedX, double normalizedY) {
        var window = minecraft.getWindow();
        double nextX = normalizedX * window.getScreenWidth();
        double nextY = normalizedY * window.getScreenHeight();
        if (nextX == xpos && nextY == ypos) {
            return;
        }
        double dx = (nextX - xpos) * window.getGuiScaledWidth() / window.getScreenWidth();
        double dy = (nextY - ypos) * window.getGuiScaledHeight() / window.getScreenHeight();
        xpos = nextX;
        ypos = nextY;
        double x = (xpos) * window.getGuiScaledWidth() / window.getScreenWidth();
        double y = (ypos) * window.getGuiScaledHeight() / window.getScreenHeight();
        // Vanilla dispatches movement only while its window is active. UE currently owns the pointer.
        Screen screen = minecraft.screen;
        screen.mouseMoved(x, y);
        if (activeButton != -1 && minecraft.screen == screen) {
            screen.mouseDragged(x, y, activeButton, dx, dy);
        }
        screen.afterMouseMove();
    }

    @Override
    public void minecraftUe$button(long window, int button, int modifiers, boolean down) {
        minecraftUe$remoteEvent = true;
        try {
            minecraftUe$vanillaButton(window, button, down ? InputConstants.PRESS : InputConstants.RELEASE, modifiers);
        } finally {
            minecraftUe$remoteEvent = false;
        }
    }

    @Override
    public void minecraftUe$scroll(long window, double horizontal, double vertical) {
        minecraftUe$remoteEvent = true;
        try {
            minecraftUe$vanillaScroll(window, horizontal, vertical);
        } finally {
            minecraftUe$remoteEvent = false;
        }
    }

    @Override
    public void minecraftUe$clearGameplayButtons() {
        activeButton = -1;
        isLeftPressed = isMiddlePressed = isRightPressed = false;
    }

    @Override
    public void minecraftUe$cancelScreenDrag(Screen screen) {
        activeButton = -1;
        screen.setDragging(false);
        if (screen instanceof AbstractContainerScreen<?> container) {
            var drag = (ContainerDragAccessor) container;
            drag.minecraftUe$setQuickCrafting(false);
            drag.minecraftUe$quickCraftSlots().clear();
            drag.minecraftUe$setSkipNextRelease(false);
            drag.minecraftUe$setDoubleclick(false);
        }
    }
}
