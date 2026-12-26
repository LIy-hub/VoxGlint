package dev.minecraftue.bridge;

public interface RemoteKeyboard {
    void minecraftUe$key(long window, int action, int key, int scan, int flags);
    void minecraftUe$character(long window, int codepoint);
    void minecraftUe$resetDebugKeys();
}
