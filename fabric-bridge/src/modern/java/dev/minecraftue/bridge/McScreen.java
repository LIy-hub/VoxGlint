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

    static void resizeTitle(TitleScreen screen, int width, int height) { screen.resize(width, height); }
    static void drawTitle(TitleScreen screen, GuiGraphicsExtractor graphics, float tick) {
        screen.extractBackground(graphics, -1, -1, tick);
        screen.extractRenderState(graphics, -1, -1, tick);
    }
    static void drawSearch(EditBox box, GuiGraphicsExtractor g, int x, int y, float tick) {
        box.extractRenderState(g, x, y, tick);
    }
    static boolean clickSearch(EditBox box, MouseButtonEvent event, boolean twice) { return box.mouseClicked(event, twice); }
    static boolean keySearch(EditBox box, KeyEvent event) { return box.keyPressed(event); }
    static boolean typeSearch(EditBox box, CharacterEvent event) { return box.charTyped(event); }

    abstract static class ContinueButton extends Button {
        ContinueButton(int x, int y, int w, int h, Component label, OnPress action, CreateNarration narration) {
            super(x, y, w, h, label, action, narration);
        }
    }
}
