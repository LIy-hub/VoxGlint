package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.block.dispatch.BlockStateModel;
import net.minecraft.client.renderer.block.dispatch.BlockStateModelPart;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.Direction;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.util.RandomSource;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.CarpetBlock;
import net.minecraft.world.level.block.HalfTransparentBlock;
import net.minecraft.world.level.block.LeavesBlock;
import net.minecraft.world.level.block.LiquidBlock;
import net.minecraft.world.level.block.RenderShape;
import net.minecraft.world.level.block.SlabBlock;
import net.minecraft.world.level.block.SnowLayerBlock;
import net.minecraft.world.level.block.StairBlock;
import net.minecraft.world.level.block.WallBlock;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.BlockStateProperties;
import org.slf4j.Logger;

import java.lang.ref.WeakReference;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * Extracts canonical block face sprite rectangles from the active Minecraft block atlas and
 * baked block state models so UE Ring 0 clipmap can pack a GPU Texture2DArray.
 */
final class ClipmapBlockTextures {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final Direction[] SIDE_DIRECTIONS = {
            Direction.NORTH, Direction.EAST, Direction.SOUTH, Direction.WEST
    };
    private static final int TINT_TOP = 1 << 0;
    private static final int TINT_SIDE = 1 << 1;
    private static final int TINT_BOTTOM = 1 << 2;
    private static final int TINT_OVERLAY = 1 << 3;
    private static final int FLAG_IS_LEAVES = 1 << 0;
    private static final int FLAG_HAS_SIDE_OVERLAY = 1 << 1;
    private static final int HEADER_BYTES = 4 + 4 + 2; // AtlasWidth, AtlasHeight, EntryCount
    private static final int ENTRY_FIXED_BYTES = 2 + 4 * 8 + 2; // KeyLen + 4*(x,y,w,h) + TintFaceMask + Flags
    private static final int MAX_KEY_BYTES = 256;
    private static final int MAX_ENTRIES = 0xFFFF;
    private static final SpriteRect EMPTY_RECT = new SpriteRect(0, 0, 0, 0);

    private static WeakReference<BlockStateModelSet> cachedModels = new WeakReference<>(null);
    private static WeakReference<Object> cachedTexture = new WeakReference<>(null);
    private static int cachedExportWidth;
    private static int cachedExportHeight;
    private static int cachedScaleShift;
    private static ByteBuffer cachedFrame;

    private ClipmapBlockTextures() {}

    static ByteBuffer encode(BlockStateModelSet models, TextureAtlas atlas) {
        if (models == null || atlas == null) {
            return null;
        }
        var size = McAtlas.size(atlas);
        var layout = TerrainAtlasCache.Layout.forSource(size.width(), size.height(),
                size.mips(), BridgeWire.MAX_ATLAS_EDGE, BridgeWire.MAX_ATLAS_MIPS);
        return encode(models, atlas, layout);
    }

    static ByteBuffer encode(BlockStateModelSet models, TextureAtlas atlas, TerrainAtlasCache.Layout layout) {
        if (models == null || atlas == null || layout == null) {
            return null;
        }
        var size = McAtlas.size(atlas);
        int atlasWidth = size.width();
        int atlasHeight = size.height();
        int exportWidth = layout.width();
        int exportHeight = layout.height();
        int scaleShift = layout.scaleShift();
        if (atlasWidth <= 0 || atlasHeight <= 0 || exportWidth <= 0 || exportHeight <= 0
                || exportWidth > BridgeWire.MAX_ATLAS_EDGE || exportHeight > BridgeWire.MAX_ATLAS_EDGE) {
            return null;
        }

        if (cachedFrame != null && cachedModels.get() == models && cachedTexture.get() == McAtlas.generation(atlas)
                && cachedExportWidth == exportWidth && cachedExportHeight == exportHeight
                && cachedScaleShift == scaleShift) {
            return cachedFrame.duplicate();
        }

        Identifier atlasLocation = atlas.location();
        TextureAtlasSprite missingSprite = McTerrain.missing(atlas);
        BlockStateModel missingModel = McQuads.missing(models);
        RandomSource random = RandomSource.create(42L);
        List<BlockStateModelPart> parts = new ArrayList<>();
        List<Entry> entries = new ArrayList<>(768);
        int payloadBytes = HEADER_BYTES;

        List<Block> blocks = new ArrayList<>();
        BuiltInRegistries.BLOCK.forEach(blocks::add);
        // Preserve vanilla coverage and spend the remaining wire budget on solid mod models first.
        blocks.sort(java.util.Comparator.comparingInt(block -> {
            if (BuiltInRegistries.BLOCK.getKey(block).getNamespace().equals("minecraft")) return 0;
            var state = block.defaultBlockState();
            return state.canOcclude() && McTerrain.solid(state) ? 1 : 2;
        }));
        for (Block block : blocks) {
            BlockState defaultState = block.defaultBlockState();
            Identifier id = BuiltInRegistries.BLOCK.getKey(block);
            if (!shouldInclude(block, defaultState, id)) {
                continue;
            }
            String baseKey = id.toString();
            boolean vanilla = id.getNamespace().equals("minecraft");
            boolean isLeaves = (block instanceof LeavesBlock) || id.getPath().endsWith("_leaves");

            BlockState baseState = defaultState;
            if (vanilla && baseState.hasProperty(BlockStateProperties.SNOWY)) {
                baseState = baseState.setValue(BlockStateProperties.SNOWY, false);
            }
            if (vanilla && baseState.hasProperty(BlockStateProperties.AXIS)) {
                baseState = baseState.setValue(BlockStateProperties.AXIS, Direction.Axis.Y);
            }
            if (vanilla && baseState.hasProperty(BlockStateProperties.LIT)) {
                baseState = baseState.setValue(BlockStateProperties.LIT, false);
            }

            payloadBytes = tryAddEntry(entries, payloadBytes, baseKey, baseState, isLeaves,
                    models, missingModel, atlasLocation, missingSprite, atlasWidth, atlasHeight,
                    exportWidth, exportHeight, scaleShift, random, parts);

            if (baseState.hasProperty(BlockStateProperties.SNOWY)) {
                payloadBytes = tryAddEntry(entries, payloadBytes, baseKey + "[snowy=true]",
                        baseState.setValue(BlockStateProperties.SNOWY, true), isLeaves,
                        models, missingModel, atlasLocation, missingSprite, atlasWidth, atlasHeight,
                        exportWidth, exportHeight, scaleShift, random, parts);
            }
            if (vanilla && baseState.hasProperty(BlockStateProperties.AXIS)) {
                payloadBytes = tryAddEntry(entries, payloadBytes, baseKey + "[axis=x]",
                        baseState.setValue(BlockStateProperties.AXIS, Direction.Axis.X), isLeaves,
                        models, missingModel, atlasLocation, missingSprite, atlasWidth, atlasHeight,
                        exportWidth, exportHeight, scaleShift, random, parts);
                payloadBytes = tryAddEntry(entries, payloadBytes, baseKey + "[axis=z]",
                        baseState.setValue(BlockStateProperties.AXIS, Direction.Axis.Z), isLeaves,
                        models, missingModel, atlasLocation, missingSprite, atlasWidth, atlasHeight,
                        exportWidth, exportHeight, scaleShift, random, parts);
            }
            if (baseState.hasProperty(BlockStateProperties.LIT)) {
                payloadBytes = tryAddEntry(entries, payloadBytes, baseKey + "[lit=true]",
                        baseState.setValue(BlockStateProperties.LIT, true), isLeaves,
                        models, missingModel, atlasLocation, missingSprite, atlasWidth, atlasHeight,
                        exportWidth, exportHeight, scaleShift, random, parts);
                if (baseState.hasProperty(BlockStateProperties.SNOWY)) {
                    payloadBytes = tryAddEntry(entries, payloadBytes, baseKey + "[lit=true,snowy=true]",
                            baseState.setValue(BlockStateProperties.LIT, true).setValue(BlockStateProperties.SNOWY, true),
                            isLeaves, models, missingModel, atlasLocation, missingSprite, atlasWidth, atlasHeight,
                            exportWidth, exportHeight, scaleShift, random, parts);
                }
            }
        }

        if (entries.isEmpty()) {
            return null;
        }

        ByteBuffer frame = BridgeWire.frame(BridgeWire.CLIPMAP_BLOCK_TEXTURES, payloadBytes);
        frame.putInt(exportWidth);
        frame.putInt(exportHeight);
        frame.putShort((short) entries.size());
        for (Entry entry : entries) {
            frame.putShort((short) entry.key.length);
            frame.put(entry.key);
            putRect(frame, entry.top);
            putRect(frame, entry.side);
            putRect(frame, entry.bottom);
            putRect(frame, entry.overlay);
            frame.put((byte) entry.tintFaceMask);
            frame.put((byte) entry.flags);
        }
        ByteBuffer ready = frame.flip().asReadOnlyBuffer();
        cachedModels = new WeakReference<>(models);
        cachedTexture = new WeakReference<>(McAtlas.generation(atlas));
        cachedExportWidth = exportWidth;
        cachedExportHeight = exportHeight;
        cachedScaleShift = scaleShift;
        cachedFrame = ready;
        LOGGER.info("Minecraft UE clipmap block textures encoded: {} entries ({} bytes, atlas {}x{}, shift={})",
                entries.size(), payloadBytes, exportWidth, exportHeight, scaleShift);
        return ready.duplicate();
    }

    private static boolean shouldInclude(Block block, BlockState defaultState, Identifier id) {
        if (defaultState.isAir() || block instanceof LiquidBlock || !defaultState.getFluidState().isEmpty()) {
            return false;
        }
        if (defaultState.getRenderShape() != RenderShape.MODEL) {
            return false;
        }
        if (McTerrain.solid(defaultState) || defaultState.canOcclude()) {
            return true;
        }
        if (block instanceof LeavesBlock || id.getPath().endsWith("_leaves")) {
            return true;
        }
        if (block instanceof HalfTransparentBlock || block instanceof SnowLayerBlock
                || block instanceof SlabBlock || block instanceof StairBlock
                || block instanceof WallBlock || block instanceof CarpetBlock) {
            return true;
        }
        return block == Blocks.POWDER_SNOW || block == Blocks.DIRT_PATH || block == Blocks.FARMLAND
                || block == Blocks.SOUL_SAND || block == Blocks.CACTUS
                || block == Blocks.MANGROVE_ROOTS || block == Blocks.MUDDY_MANGROVE_ROOTS
                || block == Blocks.MOSS_CARPET || id.getPath().equals("pale_moss_carpet") && id.getNamespace().equals("minecraft");
    }

    private static int tryAddEntry(List<Entry> entries, int payloadBytes, String key, BlockState state,
                                   boolean isLeaves, BlockStateModelSet models, BlockStateModel missingModel,
                                   Identifier atlasLocation, TextureAtlasSprite missingSprite,
                                   int atlasWidth, int atlasHeight,
                                   int exportWidth, int exportHeight, int scaleShift,
                                   RandomSource random, List<BlockStateModelPart> parts) {
        if (entries.size() >= MAX_ENTRIES) {
            return payloadBytes;
        }
        byte[] keyBytes = encodeAsciiKey(key);
        if (keyBytes == null) {
            return payloadBytes;
        }
        int entryBytes = ENTRY_FIXED_BYTES + keyBytes.length;
        if (payloadBytes + entryBytes > BridgeWire.MAX_CLIPMAP_BLOCK_TEXTURES_BYTES) {
            return payloadBytes;
        }
        try {
            Entry entry = extractEntry(keyBytes, state, isLeaves, models, missingModel,
                    atlasLocation, missingSprite, atlasWidth, atlasHeight,
                    exportWidth, exportHeight, scaleShift, random, parts);
            if (entry != null) {
                entries.add(entry);
                return payloadBytes + entryBytes;
            }
        } catch (RuntimeException failure) {
            LOGGER.debug("Skipping clipmap block texture extraction for {}", key, failure);
        }
        return payloadBytes;
    }

    private static Entry extractEntry(byte[] keyBytes, BlockState state, boolean isLeaves,
                                      BlockStateModelSet models, BlockStateModel missingModel,
                                      Identifier atlasLocation, TextureAtlasSprite missingSprite,
                                      int atlasWidth, int atlasHeight,
                                      int exportWidth, int exportHeight, int scaleShift,
                                      RandomSource random, List<BlockStateModelPart> parts) {
        BlockStateModel model = McQuads.model(models, state);
        if (model == null || model == missingModel) {
            return null;
        }
        parts.clear();
        McQuads.collect(models, state, random, 42L, parts);

        FaceSample top = extractSingleFace(parts, Direction.UP, atlasLocation, missingSprite,
                atlasWidth, atlasHeight, exportWidth, exportHeight, scaleShift);
        FaceSample bottom = extractSingleFace(parts, Direction.DOWN, atlasLocation, missingSprite,
                atlasWidth, atlasHeight, exportWidth, exportHeight, scaleShift);

        SideSample side = null;
        for (Direction dir : SIDE_DIRECTIONS) {
            side = extractSideFace(parts, dir, atlasLocation, missingSprite,
                    atlasWidth, atlasHeight, exportWidth, exportHeight, scaleShift);
            if (side != null) {
                break;
            }
        }

        FaceSample particleFallback = null;
        if (top == null || bottom == null || side == null) {
            var particle = McQuads.particle(model);
            if (particle != null) {
                SpriteRect rect = rectOf(particle, atlasLocation, missingSprite,
                        atlasWidth, atlasHeight, exportWidth, exportHeight, scaleShift);
                if (rect != null) {
                    particleFallback = new FaceSample(rect, false);
                }
            }
        }

        FaceSample resolvedSide = side != null ? side.base
                : (top != null ? top : (bottom != null ? bottom : particleFallback));
        FaceSample resolvedTop = top != null ? top
                : (resolvedSide != null ? resolvedSide : (bottom != null ? bottom : particleFallback));
        FaceSample resolvedBottom = bottom != null ? bottom
                : (resolvedTop != null ? resolvedTop : (resolvedSide != null ? resolvedSide : particleFallback));

        if (resolvedTop == null || resolvedSide == null || resolvedBottom == null) {
            return null;
        }

        FaceSample overlay = side != null ? side.overlay : null;
        int tintFaceMask = 0;
        if (resolvedTop.tinted) {
            tintFaceMask |= TINT_TOP;
        }
        if (resolvedSide.tinted) {
            tintFaceMask |= TINT_SIDE;
        }
        if (resolvedBottom.tinted) {
            tintFaceMask |= TINT_BOTTOM;
        }
        int flags = isLeaves ? FLAG_IS_LEAVES : 0;
        SpriteRect overlayRect = EMPTY_RECT;
        if (overlay != null) {
            overlayRect = overlay.rect;
            flags |= FLAG_HAS_SIDE_OVERLAY;
            if (overlay.tinted) {
                tintFaceMask |= TINT_OVERLAY;
            }
        }

        return new Entry(keyBytes, resolvedTop.rect, resolvedSide.rect, resolvedBottom.rect,
                overlayRect, tintFaceMask, flags);
    }

    private static FaceSample extractSingleFace(List<BlockStateModelPart> parts, Direction dir,
                                                Identifier atlasLocation, TextureAtlasSprite missingSprite,
                                                int atlasWidth, int atlasHeight,
                                                int exportWidth, int exportHeight, int scaleShift) {
        FaceSample best = null;
        float bestArea = -1.0f;
        boolean bestCulled = false;

        for (BlockStateModelPart part : parts) {
            for (BakedQuad quad : part.getQuads(dir)) {
                SpriteRect rect = rectOf(McQuads.material(quad).sprite(), atlasLocation, missingSprite,
                        atlasWidth, atlasHeight, exportWidth, exportHeight, scaleShift);
                if (rect == null) {
                    continue;
                }
                float area = quadArea(quad);
                if (best == null || area > bestArea + 1e-4f || (!bestCulled && Math.abs(area - bestArea) <= 1e-4f)) {
                    best = new FaceSample(rect, McQuads.material(quad).isTinted());
                    bestArea = area;
                    bestCulled = true;
                }
            }
            for (BakedQuad quad : part.getQuads(null)) {
                if (McQuads.direction(quad) != dir) {
                    continue;
                }
                SpriteRect rect = rectOf(McQuads.material(quad).sprite(), atlasLocation, missingSprite,
                        atlasWidth, atlasHeight, exportWidth, exportHeight, scaleShift);
                if (rect == null) {
                    continue;
                }
                float area = quadArea(quad);
                if (best == null || area > bestArea + 1e-4f) {
                    best = new FaceSample(rect, McQuads.material(quad).isTinted());
                    bestArea = area;
                    bestCulled = false;
                }
            }
        }
        return best;
    }

    private static SideSample extractSideFace(List<BlockStateModelPart> parts, Direction dir,
                                              Identifier atlasLocation, TextureAtlasSprite missingSprite,
                                              int atlasWidth, int atlasHeight,
                                              int exportWidth, int exportHeight, int scaleShift) {
        FaceSample bestAny = null;
        float bestAnyArea = -1.0f;
        boolean bestAnyCulled = false;

        FaceSample bestUntinted = null;
        float bestUntintedArea = -1.0f;
        boolean bestUntintedCulled = false;

        FaceSample bestTinted = null;
        float bestTintedArea = -1.0f;
        boolean bestTintedCulled = false;

        for (BlockStateModelPart part : parts) {
            for (int pass = 0; pass < 2; pass++) {
                boolean culled = pass == 0;
                List<BakedQuad> quads = culled ? part.getQuads(dir) : part.getQuads(null);
                for (BakedQuad quad : quads) {
                    if (!culled && McQuads.direction(quad) != dir) {
                        continue;
                    }
                    var material = McQuads.material(quad);
                    SpriteRect rect = rectOf(material.sprite(), atlasLocation, missingSprite,
                            atlasWidth, atlasHeight, exportWidth, exportHeight, scaleShift);
                    if (rect == null) {
                        continue;
                    }
                    float area = quadArea(quad);
                    boolean tinted = material.isTinted();
                    if (bestAny == null || area > bestAnyArea + 1e-4f
                            || (culled && !bestAnyCulled && Math.abs(area - bestAnyArea) <= 1e-4f)) {
                        bestAny = new FaceSample(rect, tinted);
                        bestAnyArea = area;
                        bestAnyCulled = culled;
                    }
                    if (tinted) {
                        if (bestTinted == null || area > bestTintedArea + 1e-4f
                                || (culled && !bestTintedCulled && Math.abs(area - bestTintedArea) <= 1e-4f)) {
                            bestTinted = new FaceSample(rect, true);
                            bestTintedArea = area;
                            bestTintedCulled = culled;
                        }
                    } else {
                        if (bestUntinted == null || area > bestUntintedArea + 1e-4f
                                || (culled && !bestUntintedCulled && Math.abs(area - bestUntintedArea) <= 1e-4f)) {
                            bestUntinted = new FaceSample(rect, false);
                            bestUntintedArea = area;
                            bestUntintedCulled = culled;
                        }
                    }
                }
            }
        }

        if (bestAny == null) {
            return null;
        }
        // Blocks like grass_block layer a tinted side overlay over an untinted dirt/side base quad.
        if (bestUntinted != null && bestTinted != null && !bestUntinted.rect.equals(bestTinted.rect)) {
            return new SideSample(bestUntinted, bestTinted);
        }
        return new SideSample(bestAny, null);
    }

    private static SpriteRect rectOf(TextureAtlasSprite sprite, Identifier atlasLocation,
                                     TextureAtlasSprite missingSprite, int atlasWidth, int atlasHeight,
                                     int exportWidth, int exportHeight, int scaleShift) {
        if (sprite == null || sprite == missingSprite || !atlasLocation.equals(sprite.atlasLocation())) {
            return null;
        }
        var contents = sprite.contents();
        if (contents == null) {
            return null;
        }
        int padding = McAtlas.padding(sprite);
        int x = sprite.getX() + padding;
        int y = sprite.getY() + padding;
        int w = contents.width();
        int h = contents.height();
        if (w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > atlasWidth || y + h > atlasHeight) {
            return null;
        }
        int ex = BridgeMath.clamp(x >> scaleShift, 0, exportWidth - 1);
        int ey = BridgeMath.clamp(y >> scaleShift, 0, exportHeight - 1);
        int ew = Math.max(1, Math.min(exportWidth - ex, w >> scaleShift));
        int eh = Math.max(1, Math.min(exportHeight - ey, h >> scaleShift));
        if (ex + ew > exportWidth || ey + eh > exportHeight) {
            return null;
        }
        if (ex > 0xFFFF || ey > 0xFFFF || ew > 0xFFFF || eh > 0xFFFF) {
            return null;
        }
        return new SpriteRect(ex, ey, ew, eh);
    }

    static float quadArea(BakedQuad quad) {
        var a = McQuads.position(quad, 0);
        var b = McQuads.position(quad, 1);
        var c = McQuads.position(quad, 2);
        var d = McQuads.position(quad, 3);
        float ax = c.x() - a.x();
        float ay = c.y() - a.y();
        float az = c.z() - a.z();
        float bx = d.x() - b.x();
        float by = d.y() - b.y();
        float bz = d.z() - b.z();
        float cx = ay * bz - az * by;
        float cy = az * bx - ax * bz;
        float cz = ax * by - ay * bx;
        return 0.5f * (float) Math.sqrt(cx * cx + cy * cy + cz * cz);
    }

    private static byte[] encodeAsciiKey(String key) {
        byte[] bytes = key.getBytes(StandardCharsets.UTF_8);
        if (bytes.length == 0 || bytes.length > MAX_KEY_BYTES) {
            return null;
        }
        for (byte b : bytes) {
            int c = b & 0xFF;
            if (c < 33 || c > 126) {
                return null;
            }
        }
        return bytes;
    }

    private static void putRect(ByteBuffer frame, SpriteRect rect) {
        frame.putShort((short) rect.x);
        frame.putShort((short) rect.y);
        frame.putShort((short) rect.w);
        frame.putShort((short) rect.h);
    }

    private record SpriteRect(int x, int y, int w, int h) {}

    private record FaceSample(SpriteRect rect, boolean tinted) {}

    private record SideSample(FaceSample base, FaceSample overlay) {}

    private record Entry(byte[] key, SpriteRect top, SpriteRect side, SpriteRect bottom, SpriteRect overlay,
                         int tintFaceMask, int flags) {}
}
