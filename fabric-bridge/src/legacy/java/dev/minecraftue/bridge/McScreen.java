package dev.minecraftue.bridge;

import dev.minecraftue.bridge.LegacyInput.Character;
import dev.minecraftue.bridge.LegacyInput.Key;
import dev.minecraftue.bridge.LegacyInput.Pointer;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphics;
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.components.EditBox;
import net.minecraft.client.gui.components.Renderable;
import net.minecraft.client.gui.screens.TitleScreen;
import net.minecraft.network.chat.Component;

/** Convert immediate-mode screen callbacks to the shared settings and startup screens. */
abstract class McScreen extends McScreenBase {
    McScreen(Component title) { super(title); }

    @Override
    public final void render(GuiGraphics graphics, int x, int y, float tick) {
        var g = new LegacyGraphics(graphics);
        extractBackground(g, x, y, tick);
        extractRenderState(g, x, y, tick);
    }

    public void extractRenderState(LegacyGraphics graphics, int x, int y, float tick) {
        for (var child : children()) {
            if (child instanceof Renderable widget) widget.render(graphics.raw(), x, y, tick);
        }
    }

    static void resizeTitle(TitleScreen screen, int width, int height) {
        screen.resize(Minecraft.getInstance(), width, height);
    }
    static void drawTitle(TitleScreen screen, LegacyGraphics graphics, float tick) {
        screen.render(graphics.raw(), -1, -1, tick);
    }
    static void drawSearch(EditBox box, LegacyGraphics graphics, int x, int y, float tick) {
        box.render(graphics.raw(), x, y, tick);
    }
    static boolean clickSearch(EditBox box, Pointer event, boolean twice) {
        return box.mouseClicked(event.x(), event.y(), event.button());
    }
    static boolean keySearch(EditBox box, Key event) { return box.keyPressed(event.key(), event.scan(), event.modifiers()); }
    static boolean typeSearch(EditBox box, Character event) { return box.charTyped(event.value(), event.modifiers()); }

    @Override public boolean mouseClicked(double x, double y, int button) {
        return mouseClicked(new Pointer(x, y, button), false);
    }
    public boolean mouseClicked(Pointer event, boolean twice) {
        return super.mouseClicked(event.x(), event.y(), event.button());
    }
    @Override public boolean mouseDragged(double x, double y, int button, double dx, double dy) {
        return mouseDragged(new Pointer(x, y, button), dx, dy);
    }
    public boolean mouseDragged(Pointer event, double dx, double dy) {
        return super.mouseDragged(event.x(), event.y(), event.button(), dx, dy);
    }
    @Override public boolean mouseReleased(double x, double y, int button) {
        return mouseReleased(new Pointer(x, y, button));
    }
    public boolean mouseReleased(Pointer event) { return super.mouseReleased(event.x(), event.y(), event.button()); }
    @Override public boolean keyPressed(int key, int scan, int mods) { return keyPressed(new Key(key, scan, mods)); }
    public boolean keyPressed(Key event) { return super.keyPressed(event.key(), event.scan(), event.modifiers()); }
    @Override public boolean charTyped(char c, int mods) { return charTyped(new Character(c, mods)); }
    public boolean charTyped(Character event) { return super.charTyped(event.value(), event.modifiers()); }

    abstract static class ContinueButton extends Button {
        ContinueButton(int x, int y, int w, int h, Component label, OnPress action, CreateNarration narration) {
            super(x, y, w, h, label, action, narration);
        }
        @Override
        protected void renderWidget(GuiGraphics g, int x, int y, float tick) {
            extractContents(new LegacyGraphics(g), x, y, tick);
        }
        protected abstract void extractContents(LegacyGraphics g, int x, int y, float tick);
    }
}
