package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import dev.minecraftue.bridge.mixin.TextureAtlasAccessor;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import java.nio.ByteBuffer;
import java.util.Collection;
import dev.minecraftue.bridge.mixin.TextureAtlasSpriteAccessor;
import net.minecraft.data.AtlasIds;

final class McAtlas {
    private McAtlas() {}
    record Size(int width, int height, int mips) {}
    static Size size(TextureAtlas atlas) {
        var texture = McTextureHandles.atlas(atlas);
        if (texture == null || texture.isClosed()) throw new IllegalStateException("Missing or closed atlas texture");
        return new Size(texture.getWidth(0), texture.getHeight(0), texture.getMipLevels());
    }
    static TextureAtlas blocks(Minecraft mc) { return mc.getAtlasManager().getAtlasOrThrow(AtlasIds.BLOCKS); }
    static Object generation(TextureAtlas atlas) { return McTextureHandles.atlas(atlas); }
    static Collection<TextureAtlasSprite> sprites(TextureAtlas atlas) {
        return ((TextureAtlasAccessor) atlas).minecraftUe$getSprites();
    }
    static int[] frames(SpriteContents contents) {
        return contents.isAnimated() ? contents.getUniqueFrames().toIntArray() : new int[] {0};
    }
    static int padding(TextureAtlasSprite sprite) { return ((TextureAtlasSpriteAccessor) sprite).minecraftUe$getPadding(); }
    static int pixel(NativeImage image, int x, int y) { return image.getPixel(x, y); }
    static ByteBuffer pixels(NativeImage image) { return image.getPixelBytes(); }
}
