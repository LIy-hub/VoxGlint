package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.mixin.SpriteContentsAccessor;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.resources.Identifier;
import org.slf4j.Logger;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;

/** Minecraft limits the entire atlas to the smallest power of two dividing any sprite edge. */
public final class TerrainMipAlignment {
    private static final Logger LOGGER = LogUtils.getLogger();

    private TerrainMipAlignment() {}

    public static List<SpriteContents> align(List<SpriteContents> sprites, int mipLevel) {
        if (mipLevel <= 0 || mipLevel >= BridgeWire.MAX_ATLAS_MIPS) return sprites;
        int grid = 1 << mipLevel;
        int actual = grid;
        for (var sprite : sprites) {
            actual = Math.min(actual, alignment(sprite));
            if (actual == 1) break;
        }
        if (actual == grid) return sprites;

        var byName = new HashMap<Identifier, SpriteContents>(sprites.size() * 2);
        for (var sprite : sprites) byName.put(sprite.name(), sprite);

        // A real albedo sprite or animation can still limit the atlas. Do not resize
        // any sidecar if that would leave the effective mip count unchanged.
        record Candidate(int index, NativeImage image) {}
        var candidates = new ArrayList<Candidate>();
        for (int i = 0; i < sprites.size(); i++) {
            var sprite = sprites.get(i);
            int limit = alignment(sprite);
            if (limit >= grid) continue;
            if (TerrainMaterialAtlas.isSidecarSprite(sprite.name(), byName)) {
                NativeImage[] images = ((SpriteContentsAccessor) sprite).minecraftUe$getMipImages();
                if (images.length == 1 && images[0].getWidth() == sprite.width()
                        && images[0].getHeight() == sprite.height() && !McSidecarSprite.animated(sprite)) {
                    candidates.add(new Candidate(i, images[0]));
                    continue;
                }
            }
            grid = limit;
            if (grid == actual) return sprites;
        }

        // The loader may supply an immutable list. Keep ownership of originals until all
        // replacements succeed. The atlas will own and close the returned sprites.
        var result = new ArrayList<>(sprites);
        try {
            for (var candidate : candidates) {
                var sprite = sprites.get(candidate.index());
                if (alignment(sprite) >= grid) continue;
                int width = alignedSize(sprite.width(), grid);
                int height = alignedSize(sprite.height(), grid);
                var resized = new NativeImage(candidate.image().format(), width, height, false);
                try {
                    // This copy is only for the vanilla sprite. TerrainMaterialAtlas still
                    // decodes the original PNG, including its packed LabPBR data channels.
                    candidate.image().resizeSubRectTo(0, 0, sprite.width(), sprite.height(), resized);
                    result.set(candidate.index(), McSidecarSprite.copy(sprite, new FrameSize(width, height), resized));
                } catch (RuntimeException | Error failure) {
                    resized.close();
                    throw failure;
                }
                LOGGER.info("Aligned atlas sidecar {} from {}x{} to {}x{} for mip level {}",
                        sprite.name(), sprite.width(), sprite.height(), width, height, Integer.numberOfTrailingZeros(grid));
            }
        } catch (RuntimeException | Error failure) {
            closeReplaced(result, sprites);
            throw failure;
        }
        closeReplaced(sprites, result);
        return result;
    }

    private static int alignment(SpriteContents sprite) {
        return Integer.lowestOneBit(sprite.width() | sprite.height());
    }

    private static int alignedSize(int size, int grid) {
        return Math.max(grid, (size + grid / 2) & -grid);
    }

    private static void closeReplaced(List<SpriteContents> from, List<SpriteContents> to) {
        for (int i = 0; i < from.size(); i++) {
            if (from.get(i) != to.get(i)) from.get(i).close();
        }
    }
}
