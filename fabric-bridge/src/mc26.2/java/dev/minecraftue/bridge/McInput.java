package dev.minecraftue.bridge;

import net.minecraft.client.input.KeyEvent;

/** v30 carries Windows set-1 scan codes and GLFW button/modifier ordering. */
final class McInput {
    private McInput() {}

    static int button(int wire) { return wire; }
    static int modifiers(int flags) { return flags; }
    static float horizontal(float amount) { return amount; }
    static void dispatch(RemoteKeyboard keyboard, long window, int action, KeyEvent key) {
        keyboard.minecraftUe$key(window, action, key);
    }
    static KeyEvent key(int scan, int flags) { return new KeyEvent(GlfwKeys.key(scan), scan, flags); }
}
