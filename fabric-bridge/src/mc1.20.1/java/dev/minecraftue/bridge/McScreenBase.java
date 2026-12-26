package dev.minecraftue.bridge;

import net.minecraft.client.gui.screens.Screen;
import net.minecraft.network.chat.Component;

abstract class McScreenBase extends Screen {
    McScreenBase(Component title) { super(title); }

    public void extractBackground(LegacyGraphics graphics, int x, int y, float tick) {
        super.renderBackground(graphics.raw());
    }

    @Override public final boolean mouseScrolled(double x, double y, double amount) {
        return mouseScrolled(x, y, 0, amount);
    }

    public boolean mouseScrolled(double x, double y, double horizontal, double vertical) {
        return super.mouseScrolled(x, y, vertical);
    }
}
