package dev.minecraftue.bridge;

import com.mojang.blaze3d.buffers.GpuBuffer;
import com.mojang.blaze3d.opengl.GlTexture;
import com.mojang.blaze3d.systems.CommandEncoder;
import com.mojang.blaze3d.textures.GpuTexture;

final class McReadback {
    private McReadback() {}

    static int glId(GpuTexture texture) { return texture instanceof GlTexture gl ? gl.glId() : 0; }

    static void read(CommandEncoder encoder, GpuTexture texture, GpuBuffer buffer, long offset, Runnable done, int mip) {
        encoder.copyTextureToBuffer(texture, buffer, offset, done, mip);
    }

    static void read(CommandEncoder encoder, GpuTexture texture, GpuBuffer buffer, long offset, Runnable done,
                     int mip, int x, int y, int width, int height) {
        encoder.copyTextureToBuffer(texture, buffer, offset, done, mip, x, y, width, height);
    }
}
