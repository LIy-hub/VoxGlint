package dev.minecraftue.bridge;

import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.components.EditBox;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.TitleScreen;
import net.minecraft.network.chat.Component;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.input.CharacterEvent;
import net.minecraft.client.input.KeyEvent;
import net.minecraft.client.input.MouseButtonEvent;

abstract class McScreen extends Screen {
    McScreen(Component title) { super(title); }

    @Override
    public final void extractRenderState(GuiGraphicsExtractor graphics) {
        extractRenderState(graphics, graphics.mouseX(), graphics.mouseY(), graphics.partialTicks());
    }

    public void extractRenderState(GuiGraphicsExtractor graphics, int x, int y, float partialTick) {
        super.extractRenderState(graphics);
    }

    @Override
    public final void extractBackground(GuiGraphicsExtractor graphics) {
        extractBackground(graphics, graphics.mouseX(), graphics.mouseY(), graphics.partialTicks());
    }

    public void extractBackground(GuiGraphicsExtractor graphics, int x, int y, float partialTick) {
        super.extractBackground(graphics);
    }

    static void resizeTitle(TitleScreen screen, int width, int height) { screen.resize(width, height); }
    static void drawTitle(TitleScreen screen, GuiGraphicsExtractor graphics, float tick) {
        graphics.extractWithoutMouse(() -> {
            screen.extractBackground(graphics);
            screen.extractRenderState(graphics);
        });
    }
    static void drawSearch(EditBox box, GuiGraphicsExtractor g, int x, int y, float tick) {
        box.extractRenderState(g);
    }
    static boolean clickSearch(EditBox box, MouseButtonEvent event, boolean twice) { return box.mouseClicked(event, twice); }
    static boolean keySearch(EditBox box, KeyEvent event) { return box.keyPressed(event); }
    static boolean typeSearch(EditBox box, CharacterEvent event) { return box.charTyped(event); }

    abstract static class ContinueButton extends Button {
        ContinueButton(int x, int y, int w, int h, Component label, OnPress action, CreateNarration narration) {
            super(x, y, w, h, label, action, narration);
        }

        @Override
        protected final void extractContents(GuiGraphicsExtractor graphics) {
            extractContents(graphics, graphics.mouseX(), graphics.mouseY(), graphics.partialTicks());
        }

        protected abstract void extractContents(GuiGraphicsExtractor graphics, int x, int y, float tick);
        protected final boolean isHoveredOrFocused() { return isHighlighted(); }
    }
}
