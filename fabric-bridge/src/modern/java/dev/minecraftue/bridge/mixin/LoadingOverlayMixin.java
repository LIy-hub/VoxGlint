package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.VoxGlintLoadingScreen;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.LoadingOverlay;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

@Mixin(LoadingOverlay.class)
abstract class LoadingOverlayMixin {
    @Shadow @Final private Minecraft minecraft;
    @Shadow @Final private boolean fadeIn;

    // Vanilla holds the Mojang backdrop through progress 1, then blends to the underlying screen from 1 to 2.
    @ModifyVariable(method = "extractRenderState", at = @At("STORE"), index = 9)
    private float minecraftUe$crossFadeIntoVoxGlint(float progress) {
        if (!fadeIn && progress > 1.0f && minecraft.gui.screen() instanceof VoxGlintLoadingScreen) {
            return 1.0f + VoxGlintLoadingScreen.fade((progress - 1.0f) * LoadingOverlay.FADE_OUT_TIME);
        }
        return progress;
    }
}
