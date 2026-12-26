package dev.minecraftue.bridge;

import com.mojang.blaze3d.pipeline.RenderTarget;

/** Command-buffer backed HUD copies. GL uses the shared immediate submission path. */
interface HudInterop {
    GpuUiCapture.Adapter adapter();
    void importObjects(int width, int height, int pid, long[] textures, long[] fences);
    void copy(RenderTarget source, int index, long previous, long next, int width, int height);
    void close(Runnable retired);
}
