package dev.minecraftue.bridge;

import net.minecraft.client.input.KeyEvent;

final class McKeyEvent {
    private McKeyEvent() {}

    static KeyEvent create(int scan, int keycode, int modifiers, boolean repeat) {
        return new KeyEvent(scan, keycode, modifiers, repeat);
    }
}
