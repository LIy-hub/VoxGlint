package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.BridgePresentation;
import dev.minecraftue.bridge.UnrealSettingsScreen;
import net.minecraft.client.OptionInstance;
import net.minecraft.client.gui.components.OptionsList;
import net.minecraft.client.gui.screens.VideoSettingsScreen;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Redirect;

import java.util.Map;

@Mixin(VideoSettingsScreen.class)
abstract class VideoSettingsScreenMixin {
    @Redirect(method = "init", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/gui/components/OptionsList;addBig(Lnet/minecraft/client/OptionInstance;)I", ordinal = 0))
    private int minecraftUe$bridgeFullscreenResolution(OptionsList list, OptionInstance<?> resolution) {
        if (!BridgePresentation.isHidden()) list.addBig(resolution);

        // 1.20.1 applies options immediately and takes a map of option keys to widgets for each row.
        var screen = (VideoSettingsScreen) (Object) this;
        var button = UnrealSettingsScreen.entry(screen, null);
        button.setX(screen.width / 2 - 155);
        button.setWidth(310);
        var key = OptionInstance.createBoolean("voxglint.settings", false);
        list.children().add(new OptionsList.Entry(Map.of(key, button)));
        return list.children().size() - 1;
    }
}
