package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.AbstractTexture;
import net.minecraft.resources.Identifier;

import java.io.IOException;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;
import com.mojang.blaze3d.GpuFormat;
import com.mojang.blaze3d.buffers.GpuBuffer;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.textures.GpuTexture;
import net.minecraft.client.renderer.texture.TextureContents;

final class McTextures {
    private McTextures() {}
    static GpuTexture gpu(AbstractTexture source) { return McTextureHandles.gpu(source); }
    static boolean missing(Minecraft mc, Identifier location, AbstractTexture source) {
        return McTextureHandles.missing(mc, location, source);
    }
    static boolean canExport(AbstractTexture source, GpuTexture gpu) {
        return McTextureHandles.canExport(source, gpu);
    }
    static boolean reloadable(AbstractTexture source, GpuTexture gpu) {
        return McTextureHandles.reloadable(source, gpu);
    }
    static TextureContents load(Minecraft mc, Identifier location, AbstractTexture source) throws IOException {
        return McTextureHandles.load(mc, location, source);
    }
    static int[] abgr(NativeImage image) { return image.getPixelsABGR(); }
    static boolean grayscale(GpuTexture gpu) { return gpu.getFormat() == GpuFormat.R8_UNORM; }
    static boolean canReadback(GpuTexture gpu) {
        return gpu.getDepthOrLayers() == 1 && (gpu.usage() & GpuTexture.USAGE_COPY_SRC) != 0
                && (gpu.getFormat() == GpuFormat.RGBA8_UNORM || grayscale(gpu));
    }

    static void read(GpuTexture gpu, int srcMip, int bytes, BooleanSupplier cancelled,
                     Consumer<byte[]> complete, Consumer<RuntimeException> error) {
        var device = RenderSystem.getDevice();
        GpuBuffer staging = device.createBuffer(() -> "Minecraft UE dynamic texture readback",
                GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, bytes);
        try {
            McReadback.read(device.createCommandEncoder(), gpu, staging, 0, () -> {
                byte[] pixels;
                try (staging) {
                    if (cancelled.getAsBoolean()) {
                        return;
                    }
                    pixels = new byte[bytes];
                    try (var mapped = staging.map(true, false)) {
                        mapped.data().get(pixels);
                    }
                } catch (RuntimeException failure) {
                    if (!cancelled.getAsBoolean()) {
                        error.accept(failure);
                    }
                    return;
                }
                complete.accept(pixels);
            }, srcMip);
        } catch (RuntimeException failure) {
            staging.close();
            throw failure;
        }
    }
}
