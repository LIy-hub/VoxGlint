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
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/** Minecraft limits the entire atlas to the smallest power of two dividing any sprite edge. */
public final class TerrainMipAlignment {
    private static final Logger LOGGER = LogUtils.getLogger();

    private TerrainMipAlignment() {}

    public static List<SpriteContents> align(List<SpriteContents> sprites, int mipLevel) {
        var expanded = expandVanilla(sprites);
        List<SpriteContents> result;
        try {
            result = alignSidecars(expanded, mipLevel);
        } catch (RuntimeException | Error failure) {
            closeReplaced(expanded, sprites);
            throw failure;
        }
        if (result != sprites) closeReplaced(sprites, result);
        return result;
    }

    /** Production pre-stitch entry. All targets preserve alpha coverage, including legacy callers without a budget probe. */
    public static List<SpriteContents> align(List<SpriteContents> sprites, int mipLevel, int maxEdge) {
        if (!AtlasPromotionSupport.supported()) {
            LOGGER.info("VoxGlint: legacy sprite stitch; PBR admission budget unavailable");
            return align(sprites, mipLevel);
        }
        // Align sidecars before probing; these are the exact final input
        // rectangles that SpriteLoader will receive, not a lower-bound area guess.
        List<SpriteContents> aligned = alignSidecars(sprites, mipLevel);
        List<SpriteContents> expanded = aligned;
        try {
            var eligible = candidates(aligned);
            var request = descriptors(aligned, eligible);
            // Bridge edge also applies to optional promotion, but never reject
            // an existing bigger Minecraft pack solely due to bridge budget.
            var plan = AtlasPromotionBudget.plan(request,
                    Math.min(maxEdge, BridgeWire.MAX_ATLAS_EDGE),
                    AtlasPromotionBudget.configuredBudget(System.getProperty("voxglint.pbrAtlasBudgetMiB")),
                    AtlasPromotionSupport.probe(mipLevel, maxEdge));
            if (plan.base() == null) {
                // Optional sidecar alignment also cannot enlarge an unfit pack.
                if (aligned != sprites) closeReplaced(aligned, sprites);
                LOGGER.warn("VoxGlint: base PBR-aligned atlas cannot fit native stitch, omitting optional resize");
                return sprites;
            }
            expanded = expandVanilla(aligned, plan.promoted());
            LOGGER.info("VoxGlint: PBR admission {}/{} textures; {} -> {} native atlas; "
                            + "nativeMaxEdge={} logicalThreePlaneBytes={} logicalThreePlaneBudgetBytes={} trials={} ({})",
                    plan.promoted().size(), eligible.size(), plan.base(), plan.admitted(),
                    maxEdge, plan.admitted().threePlaneBytes(), plan.budget(), plan.trials(), plan.reason());
        } catch (RuntimeException | Error failure) {
            if (expanded != aligned) closeReplaced(expanded, aligned);
            if (aligned != sprites) closeReplaced(aligned, sprites);
            throw failure;
        }
        if (expanded != aligned) closeReplaced(aligned, expanded);
        if (aligned != sprites) closeReplaced(sprites, aligned);
        return expanded;
    }

    private static boolean alphaSafe(Identifier id, NativeImage image) {
        // Preserve alpha-bearing baseline entries; all new cutouts intentionally
        // keep 16px albedo until their alpha/mip behavior has its own qualification.
        if (id.getPath().equals("block/grass_block_side_overlay")
                || id.getPath().equals("block/oak_leaves") || id.getPath().equals("block/ice")) return true;
        for (int y=0; y<16; y++) for (int x=0; x<16; x++)
            if ((McAtlas.pixel(image, x, y) >>> 24) != 255) return false;
        return true;
    }

    private static Set<String> candidates(List<SpriteContents> sprites) {
        var ids = new HashSet<Identifier>();
        var result = new HashSet<String>();
        for (var sprite : sprites) ids.add(sprite.name());
        for (var sprite : sprites) {
            var id = sprite.name();
            if (!VanillaPbr.known(id) || sprite.width() != 16 || sprite.height() != 16
                    || McSidecarSprite.animated(sprite) || ids.contains(id.withPath(id.getPath() + "_n"))
                    || ids.contains(id.withPath(id.getPath() + "_s"))) continue;
            var images = ((SpriteContentsAccessor) sprite).minecraftUe$getMipImages();
            if (images.length != 1 || images[0].getWidth() != 16 || images[0].getHeight() != 16
                    || VanillaPbr.match(id, images[0]) == null || !alphaSafe(id, images[0])) continue;
            result.add(id.toString());
        }
        return Set.copyOf(result);
    }

    private static List<AtlasPromotionBudget.Sprite> descriptors(List<SpriteContents> sprites, Set<String> eligible) {
        var result = new ArrayList<AtlasPromotionBudget.Sprite>(sprites.size());
        for (var sprite : sprites) {
            String name = sprite.name().toString();
            // Original common terrain takes priority under an explicit budget.
            int priority = sprite.name().getPath().matches("block/(stone|cobblestone|dirt|grass_block_.*|sand|deepslate.*|oak_.*|stone_bricks)") ? 1 : 0;
            result.add(new AtlasPromotionBudget.Sprite(name, sprite.width(), sprite.height(), eligible.contains(name), priority));
        }
        return result;
    }

    // Give only matched static sprites extra atlas space. Retain the original pixel grid
    // by exact replication, and leave animated uploads and external LabPBR pairs alone.
    private static List<SpriteContents> expandVanilla(List<SpriteContents> sprites) {
        return expandVanilla(sprites, candidates(sprites));
    }

    private static List<SpriteContents> expandVanilla(List<SpriteContents> sprites, Set<String> selected) {
        var result = new ArrayList<>(sprites);
        int expanded = 0;
        try {
            for (int i = 0; i < sprites.size(); i++) {
                var sprite = sprites.get(i);
                if (!selected.contains(sprite.name().toString())) continue;
                var images = ((SpriteContentsAccessor) sprite).minecraftUe$getMipImages();
                var scaled = VanillaPbr.expand(images[0]);
                try {
                    result.set(i, McSidecarSprite.copy(sprite, new FrameSize(64, 64), scaled));
                    expanded++;
                } catch (RuntimeException | Error failure) {
                    scaled.close();
                    throw failure;
                }
            }
        } catch (RuntimeException | Error failure) {
            closeReplaced(result, sprites);
            throw failure;
        }
        if (expanded == 0) return sprites;
        LOGGER.info("VoxGlint: reserved 64x64 PBR tiles for {} vanilla sprites", expanded);
        return result;
    }

    private static List<SpriteContents> alignSidecars(List<SpriteContents> sprites, int mipLevel) {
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
