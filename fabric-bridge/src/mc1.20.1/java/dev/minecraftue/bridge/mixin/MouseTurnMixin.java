package dev.minecraftue.bridge.mixin;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.mojang.blaze3d.Blaze3D;
import dev.minecraftue.bridge.RemoteMouse;
import net.minecraft.client.MouseHandler;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(MouseHandler.class)
abstract class MouseTurnMixin implements RemoteMouse {
    @Shadow private double accumulatedDX;
    @Shadow private double accumulatedDY;
    @Shadow private double lastMouseEventTime;
    @Unique private boolean minecraftUe$remoteTurn;

    // 1.20.1 checks focus inside turnPlayer itself. Allow only the turn dispatched by
    // RemoteControls, preserving vanilla sensitivity, spyglass and smooth camera logic.
    @ModifyExpressionValue(method = "turnPlayer", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/MouseHandler;isMouseGrabbed()Z"))
    private boolean minecraftUe$remoteGrab(boolean grabbed) {
        return grabbed || minecraftUe$remoteTurn;
    }

    @ModifyExpressionValue(method = "turnPlayer", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/Minecraft;isWindowActive()Z"))
    private boolean minecraftUe$remoteFocus(boolean active) {
        return active || minecraftUe$remoteTurn;
    }

    @Override
    public void minecraftUe$turn(double dx, double dy) {
        double physicalX = accumulatedDX;
        double physicalY = accumulatedDY;
        lastMouseEventTime = Math.max(lastMouseEventTime, Blaze3D.getTime() - 0.1);
        accumulatedDX = dx;
        accumulatedDY = dy;
        minecraftUe$remoteTurn = true;
        try {
            ((MouseHandler) (Object) this).turnPlayer();
        } finally {
            minecraftUe$remoteTurn = false;
            accumulatedDX = physicalX;
            accumulatedDY = physicalY;
        }
    }
}
