package dev.minecraftue.bridge;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.minecraftue.bridge.mixin.GlTextureAccess;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.textures.GpuTexture;

final class McReadback {
    private McReadback() {}

    static int glId(GpuTexture texture) { return texture instanceof GlTextureAccess gl ? gl.minecraftUe$glId() : 0; }

    static void read(CommandEncoder encoder, GpuTexture texture, GpuBuffer buffer, long offset, Runnable done, int mip) {
        encoder.copyTextureToBuffer(texture, buffer, offset, mip);
        RenderSystem.queueFencedTask(done);
    }

    static void read(CommandEncoder encoder, GpuTexture texture, GpuBuffer buffer, long offset, Runnable done,
                     int mip, int x, int y, int width, int height) {
        encoder.copyTextureToBuffer(texture, buffer, offset, mip, x, y, width, height);
        RenderSystem.queueFencedTask(done);
    }
}
