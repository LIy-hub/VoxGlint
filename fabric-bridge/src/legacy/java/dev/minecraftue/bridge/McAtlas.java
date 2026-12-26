package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import dev.minecraftue.bridge.mixin.TextureAtlasAccessor;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import org.lwjgl.system.MemoryUtil;

import java.nio.ByteBuffer;
import java.util.Collection;

final class McAtlas {
    private McAtlas() {}
    record Size(int width, int height, int mips) {}
    static Size size(TextureAtlas atlas) {
        var info = (TextureAtlasAccessor) atlas;
        return new Size(info.minecraftUe$width(), info.minecraftUe$height(), info.minecraftUe$lastMip() + 1);
    }
    static TextureAtlas blocks(Minecraft mc) { return mc.getModelManager().getAtlas(TextureAtlas.LOCATION_BLOCKS); }
    static Object generation(TextureAtlas atlas) {
        // The GL texture name and the atlas object can both survive reload. The stitched map cannot.
        return ((TextureAtlasAccessor) atlas).minecraftUe$sprites();
    }
    static Collection<TextureAtlasSprite> sprites(TextureAtlas atlas) {
        return ((TextureAtlasAccessor) atlas).minecraftUe$sprites().values();
    }
    static int[] frames(SpriteContents contents) {
        // 1.21.1 returns IntStream.of(1) for an unanimated image, but uploads it from (0, 0).
        return contents.getFrameCount() == 1 ? new int[] {0} : contents.getUniqueFrames().toArray();
    }
    static int padding(TextureAtlasSprite sprite) { return 0; } // Legacy stitcher packs sprites without gutters.
    static int pixel(NativeImage image, int x, int y) {
        int abgr = image.getPixelRGBA(x, y);
        return LegacyColor.fromABGR(abgr);
    }
    static ByteBuffer pixels(NativeImage image) {
        if (image.format() != NativeImage.Format.RGBA) throw new IllegalArgumentException("Expected an RGBA sprite");
        long address = image.pixels;
        if (address == 0) throw new IllegalStateException("Closed sprite");
        return MemoryUtil.memByteBuffer(address, Math.multiplyExact(image.getWidth() * 4, image.getHeight()));
    }
}
