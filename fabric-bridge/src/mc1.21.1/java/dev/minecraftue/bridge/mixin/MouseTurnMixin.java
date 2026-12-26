package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.Blaze3D;
import dev.minecraftue.bridge.RemoteControls;
import dev.minecraftue.bridge.RemoteMouse;
import net.minecraft.client.Minecraft;
import net.minecraft.client.MouseHandler;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.gen.Invoker;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(MouseHandler.class)
abstract class MouseTurnMixin implements RemoteMouse {
    @Shadow @Final private Minecraft minecraft;
    @Shadow private double accumulatedDX;
    @Shadow private double accumulatedDY;
    @Shadow private double lastHandleMovementTime;

    @Invoker("turnPlayer")
    protected abstract void minecraftUe$vanillaTurn(double elapsed);

    @Inject(method = "handleAccumulatedMovement", at = @At("HEAD"))
    private void minecraftUe$pollMouse(CallbackInfo ci) {
        RemoteControls.INSTANCE.beforeRenderMouse(minecraft);
    }

    @Override
    public void minecraftUe$turn(double dx, double dy) {
        double physicalX = accumulatedDX;
        double physicalY = accumulatedDY;
        double now = Blaze3D.getTime();
        double elapsed = Math.min(0.1, Math.max(0, now - lastHandleMovementTime));
        lastHandleMovementTime = now;
        accumulatedDX = dx;
        accumulatedDY = dy;
        try {
            minecraftUe$vanillaTurn(elapsed);
        } finally {
            accumulatedDX = physicalX;
            accumulatedDY = physicalY;
        }
    }
}
