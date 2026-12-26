package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import com.mojang.blaze3d.textures.GpuTexture;

final class TestTextures {
    private TestTextures() {}
    static java.util.List<String> lamps() {
        return java.util.List.of("magma", "lantern", "soul_lantern", "torch", "soul_torch", "redstone_torch");
    }
    static void pixel(NativeImage image, int x, int y, int argb) {
        image.setPixelRGBA(x, y, LegacyColor.fromABGR(argb));
    }
    static void fill(NativeImage image, int x, int y, int width, int height, int argb) {
        image.fillRect(x, y, width, height, LegacyColor.fromABGR(argb));
    }
    static GpuTexture allocation() { return new LegacyTexture(1, 1, 1, false); }
    static void release(GpuTexture texture) { texture.invalidate(); }
}
