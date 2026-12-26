package dev.minecraftue.bridge;

/** GLFW still passes key, scan and modifier integers separately on this family. */
final class McInput {
    private McInput() {}
    record Key(int key, int scan, int modifiers) {}
    static void dispatch(RemoteKeyboard keyboard, long window, int action, Key key) {
        keyboard.minecraftUe$key(window, action, key.key, key.scan, key.modifiers);
    }
    static int button(int wire) { return wire; }
    static int modifiers(int flags) { return flags; }
    static float horizontal(float amount) { return amount; }
    static Key key(int scan, int flags) { return new Key(GlfwKeys.key(scan), scan, flags); }
}
