package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.WorldBridge;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.components.DebugScreenOverlay;
import net.minecraft.client.gui.components.debug.DebugColumn;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyArg;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(DebugScreenOverlay.class)
abstract class DebugScreenOverlayMixin {
    @Shadow @Final private DebugColumn rightColumn;

    // Reserve the diagnostic panel before the column measures its remaining height.
    @Inject(method = "extractRenderState", at = @At(value = "INVOKE", ordinal = 1, shift = At.Shift.AFTER,
            target = "Lnet/minecraft/client/gui/components/debug/DebugColumn;newFrame()V"))
    private void minecraftue$leaveRoomForPanel(GuiGraphicsExtractor graphics, CallbackInfo ci) {
        WorldBridge.DebugStats stats = WorldBridge.INSTANCE.debugStats();
        if (stats != null) {
            ((DebugColumnAccessor) rightColumn).minecraftUe$setHeight(
                    rightColumn.getHeightSoFar() + stats.panelInset(graphics.guiHeight()));
        }
    }

    @ModifyArg(method = "extractRenderState", index = 2, at = @At(value = "INVOKE", ordinal = 1, target =
            "Lnet/minecraft/client/gui/components/DebugScreenOverlay;formatChart(Lnet/minecraft/client/KeyMapping;Lnet/minecraft/client/KeyMapping;Ljava/lang/String;Z)Ljava/lang/String;"))
    private String minecraftue$labelMinecraftFpsChart(String chart) {
        return WorldBridge.INSTANCE.isSceneBridged() ? "MC " + chart : chart;
    }
}
