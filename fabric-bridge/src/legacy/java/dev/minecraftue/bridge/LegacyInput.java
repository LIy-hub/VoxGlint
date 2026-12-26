package dev.minecraftue.bridge;

final class LegacyInput {
    private LegacyInput() {}
    record Pointer(double x, double y, int button) {}
    record Key(int key, int scan, int modifiers) {}
    record Character(char value, int modifiers) {}
}
