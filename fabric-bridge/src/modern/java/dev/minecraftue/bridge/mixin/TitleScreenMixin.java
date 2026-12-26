package dev.minecraftue.bridge.mixin;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import dev.minecraftue.bridge.BridgePresentation;
import dev.minecraftue.bridge.McWidgets;
import dev.minecraftue.bridge.RendererSetupScreen;
import dev.minecraftue.bridge.VoxGlintWordmark;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.components.LogoRenderer;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.TitleScreen;
import net.minecraft.network.chat.Component;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(TitleScreen.class)
abstract class TitleScreenMixin extends Screen {
    @Unique
    private static final int minecraftUe$EDITION_BOTTOM = LogoRenderer.DEFAULT_HEIGHT_OFFSET + LogoRenderer.LOGO_HEIGHT + 7;
    @Unique
    private Button minecraftUe$rendererSetup;

    protected TitleScreenMixin(Component title) {
        super(title);
    }

    @Inject(method = "init", at = @At("TAIL"))
    private void minecraftUe$addRendererSetup(CallbackInfo ci) {
        if (RendererSetupScreen.available()) {
            Component label = RendererSetupScreen.entryLabel();
            minecraftUe$rendererSetup = addRenderableWidget(Button.builder(label,
                    button -> minecraft.gui.setScreen(new RendererSetupScreen(this)))
                    .bounds(8, 8, font.width(label) + 16, 20).build());
            minecraftUe$updateRendererSetup();
        }
    }

    @Inject(method = "tick", at = @At("TAIL"))
    private void minecraftUe$refreshRendererSetup(CallbackInfo ci) {
        minecraftUe$updateRendererSetup();
    }

    @WrapOperation(method = "extractRenderState", at = @At(value = "INVOKE", target =
            "Lnet/minecraft/client/gui/components/LogoRenderer;extractRenderState(Lnet/minecraft/client/gui/GuiGraphicsExtractor;IF)V"))
    private void minecraftUe$extractWordmark(LogoRenderer logo, GuiGraphicsExtractor graphics, int screenWidth,
                                            float alpha, Operation<Void> original) {
        original.call(logo, graphics, screenWidth, alpha);
        if (!BridgePresentation.isHidden() || alpha <= 0.0f) {
            return;
        }

        // The first vanilla menu row starts at height / 4 + 48 in both normal and demo mode.
        int gap = height / 4 + 48 - minecraftUe$EDITION_BOTTOM;
        if (gap >= 16) {
            int centerY = minecraftUe$EDITION_BOTTOM + Math.min(gap / 2, 14);
            VoxGlintWordmark.extract(graphics, screenWidth, centerY, LogoRenderer.LOGO_WIDTH / 5, alpha);
        }
    }

    @Unique
    private void minecraftUe$updateRendererSetup() {
        if (minecraftUe$rendererSetup != null) {
            boolean show = RendererSetupScreen.showTitleEntry();
            McWidgets.show(minecraftUe$rendererSetup, show);
            if (show) {
                RendererSetupScreen.showMissingNotice(minecraft);
            }
        }
    }
}
