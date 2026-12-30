package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.client.TextureFilteringMethod;
import net.minecraft.client.renderer.texture.Stitcher;
import net.minecraft.client.renderer.texture.StitcherException;
import net.minecraft.resources.Identifier;

import java.util.List;

/** Native dry-run adapter for 26.2/26.3/26.4.1 SpriteLoader. */
final class AtlasPromotionSupport {
    static boolean supported() { return true; }

    private record SizeEntry(Identifier name, int width, int height) implements Stitcher.Entry {}

    static AtlasPromotionBudget.Probe probe(int mipLevel, int maxEdge) {
        var options = Minecraft.getInstance().options;
        int anisotropy = options.textureFiltering().get() == TextureFilteringMethod.ANISOTROPIC
                ? options.maxAnisotropyBit().get() : 0;
        return sprites -> pack(sprites, mipLevel, maxEdge, anisotropy);
    }

    private static AtlasPromotionBudget.Fit pack(List<AtlasPromotionBudget.Sprite> sprites, int mipLevel, int maxEdge, int anisotropy) {
        // SpriteLoader computes effective mip before constructing its stitcher.
        // All input rectangles are final; candidate metadata has no pixel allocation.
        if (sprites.isEmpty()) return null;
        int grid = 1 << mipLevel;
        for (var sprite : sprites) grid = Math.min(grid, Integer.lowestOneBit(sprite.width() | sprite.height()));
        int effectiveMip = Integer.numberOfTrailingZeros(grid);
        var stitcher = new Stitcher<SizeEntry>(maxEdge, maxEdge, effectiveMip, anisotropy);
        for (var sprite : sprites)
            stitcher.registerSprite(new SizeEntry(McResources.parse(sprite.name()), sprite.width(), sprite.height()));
        try {
            stitcher.stitch();
        } catch (StitcherException capacity) {
            return null; // native capacity refusal only; unexpected failures propagate
        }
        return new AtlasPromotionBudget.Fit(stitcher.getWidth(), stitcher.getHeight(), effectiveMip + 1);
    }
}
