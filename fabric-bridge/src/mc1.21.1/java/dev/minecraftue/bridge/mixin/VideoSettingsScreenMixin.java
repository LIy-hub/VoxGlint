package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.BridgePresentation;
import dev.minecraftue.bridge.UnrealSettingsScreen;
import net.minecraft.client.OptionInstance;
import net.minecraft.client.gui.components.OptionsList;
import net.minecraft.client.gui.screens.options.VideoSettingsScreen;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Redirect;

@Mixin(VideoSettingsScreen.class)
abstract class VideoSettingsScreenMixin {
    @Redirect(method = "addOptions", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/gui/components/OptionsList;addBig(Lnet/minecraft/client/OptionInstance;)V", ordinal = 0))
    private void minecraftUe$bridgeFullscreenResolution(OptionsList list, OptionInstance<?> resolution) {
        if (!BridgePresentation.isHidden()) {
            list.addBig(resolution);
        }
        list.addSmall(java.util.List.of(UnrealSettingsScreen.entry((VideoSettingsScreen) (Object) this,
                list::applyUnsavedChanges)));
    }
}
