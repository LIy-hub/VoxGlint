package dev.minecraftue.bridge;

import net.minecraft.client.gui.components.AbstractWidget;

public final class McWidgets {
    private McWidgets() {}

    public static void show(AbstractWidget widget, boolean show) {
        widget.setVisible(show);
    }
}
