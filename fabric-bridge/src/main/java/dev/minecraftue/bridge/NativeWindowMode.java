package dev.minecraftue.bridge;

public interface NativeWindowMode {
    record Bounds(int x, int y, int width, int height) {}

    void minecraftUe$syncNativeFullscreen(boolean fullscreen);
    Bounds minecraftUe$windowedBounds();
}
