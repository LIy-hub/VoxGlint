package dev.minecraftue.bridge;

import net.minecraft.client.gui.screens.Screen;
import net.minecraft.network.chat.Component;

abstract class McScreenBase extends Screen {
    McScreenBase(Component title) { super(title); }

    public void extractBackground(LegacyGraphics graphics, int x, int y, float tick) {
        super.renderBackground(graphics.raw(), x, y, tick);
    }
}
