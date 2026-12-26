package dev.minecraftue.bridge;

import com.mojang.brigadier.exceptions.CommandSyntaxException;
import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.mixin.SpriteContentsAccessor;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.block.dispatch.BlockStateModelPart;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.commands.arguments.blocks.BlockStateParser;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.HolderLookup;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.core.registries.Registries;
import net.minecraft.resources.Identifier;
import net.minecraft.resources.ResourceKey;
import net.minecraft.tags.FluidTags;
import net.minecraft.util.RandomSource;
import net.minecraft.world.level.EmptyBlockGetter;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.block.LeavesBlock;
import net.minecraft.world.level.block.RenderShape;
import net.minecraft.world.level.block.VegetationBlock;
import net.minecraft.world.level.block.state.BlockState;
import org.slf4j.Logger;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.function.IntUnaryOperator;

final class ClipmapMaterialResolver {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final Direction[] FACE_ORDER = {
            Direction.UP, Direction.NORTH, Direction.EAST, Direction.SOUTH, Direction.WEST
    };
    private static final double[] LINEAR = new double[256];
    static {
        for (int i = 0; i < LINEAR.length; i++) {
            double value = i / 255.0;
            LINEAR[i] = value <= 0.04045 ? value / 12.92 : Math.pow((value + 0.055) / 1.055, 2.4);
        }
    }

    private final TerrainMaterials materials = TerrainMaterials.load();
    private int publishedScene;
    private BridgeWire.ClipmapMaterialQuery pendingQuery;
    private final List<BridgeWire.ClipmapBlockReply> pendingBlocks = new ArrayList<>();

    boolean tick(LocalTransport.Connection connection, int scene, Minecraft minecraft,
                 ClientLevel level, BlockStateModelSet models) {
        if (!connection.controlShm.supports(ControlSharedMemory.CAP_CLIPMAP_MATERIAL_LOOKUP)) {
            publishedScene = 0;
            return true;
        }
        var biomes = level.registryAccess().lookupOrThrow(Registries.BIOME);
        if (publishedScene != scene) {
            pendingQuery = null;
            pendingBlocks.clear();
            var all = biomes.listElements().map(holder -> biome(McWorld.id(holder.key()).toString(), holder.value()))
                    .filter(entry -> {
                        if (keyBytes(entry.key()) <= BridgeWire.MAX_CLIPMAP_KEY_BYTES) return true;
                        LOGGER.warn("Biome identifier exceeds the clipmap wire limit: {}", entry.key());
                        return false;
                    }).toList();
            var frames = biomeFrames(scene, all);
            if (!frames.isEmpty() && !connection.sendTerrain(frames)) return false;
            publishedScene = scene;
        }
        if (pendingQuery == null) {
            for (int i = 0; i < 16; i++) {
                var query = connection.pollClipmapMaterialQuery();
                if (query == null) return true;
                if (query.worldSerial() == scene && query.requestId() != 0) {
                    pendingQuery = query;
                    break;
                }
            }
            if (pendingQuery == null) return true;
        }
        long deadline = System.nanoTime() + 2_000_000L;
        for (int i = 0; i < 16 && pendingBlocks.size() < pendingQuery.blocks().size(); i++) {
            pendingBlocks.add(resolveBlock(minecraft, models, pendingQuery.blocks().get(pendingBlocks.size())));
            if (System.nanoTime() >= deadline) break;
        }
        if (pendingBlocks.size() < pendingQuery.blocks().size()) return true;
        var requestedBiomes = pendingQuery.biomes().stream().map(key -> resolveBiome(biomes, key)).toList();
        var reply = BridgeWire.clipmapMaterialReply(scene, pendingQuery.requestId(), pendingBlocks, requestedBiomes);
        if (!connection.sendTerrain(reply)) return false;
        pendingQuery = null;
        pendingBlocks.clear();
        return true;
    }

    static List<ByteBuffer> biomeFrames(int scene, List<BridgeWire.ClipmapBiomeReply> entries) {
        var frames = new ArrayList<ByteBuffer>();
        int start = 0;
        int size = BridgeWire.CLIPMAP_MATERIAL_REPLY_HEADER_BYTES;
        for (int i = 0; i < entries.size(); i++) {
            int entryBytes = Short.BYTES + keyBytes(entries.get(i).key()) + BridgeWire.CLIPMAP_BIOME_REPLY_FIXED_BYTES;
            if (i - start == BridgeWire.MAX_CLIPMAP_REPLY_BIOMES
                    || size + entryBytes > BridgeWire.MAX_CLIPMAP_MATERIAL_REPLY_BYTES) {
                frames.add(BridgeWire.clipmapMaterialReply(scene, 0, List.of(), entries.subList(start, i)));
                start = i;
                size = BridgeWire.CLIPMAP_MATERIAL_REPLY_HEADER_BYTES;
            }
            size += entryBytes;
        }
        if (start < entries.size()) {
            frames.add(BridgeWire.clipmapMaterialReply(scene, 0, List.of(), entries.subList(start, entries.size())));
        }
        return frames;
    }

    private static int keyBytes(String key) {
        return key.getBytes(StandardCharsets.UTF_8).length;
    }

    private static BridgeWire.ClipmapBiomeReply biome(String key, Biome biome) {
        return new BridgeWire.ClipmapBiomeReply(key, 1, biome.getGrassColor(0.0, 0.0) & 0xffffff,
                biome.getFoliageColor() & 0xffffff, biome.getWaterColor() & 0xffffff);
    }

    private static BridgeWire.ClipmapBiomeReply resolveBiome(HolderLookup<Biome> biomes, String key) {
        Identifier id = Identifier.tryParse(key);
        return id == null ? missingBiome(key) : biomes.get(ResourceKey.create(Registries.BIOME, id))
                .map(holder -> biome(key, holder.value())).orElseGet(() -> missingBiome(key));
    }

    static BridgeWire.ClipmapBiomeReply missingBiome(String key) {
        return new BridgeWire.ClipmapBiomeReply(key, 0, 0, 0, 0);
    }

    static BridgeWire.ClipmapBlockReply missingBlock(String key) {
        return new BridgeWire.ClipmapBlockReply(key, 0, 0, 0, 0, 0, 0);
    }

    private static BlockState parseState(String key) {
        try {
            return BlockStateParser.parseForBlock(McTerrain.blockLookup(), key, false).blockState();
        } catch (CommandSyntaxException invalidState) {
            return null;
        }
    }

    private BridgeWire.ClipmapBlockReply resolveBlock(Minecraft minecraft, BlockStateModelSet models, String key) {
        var state = parseState(key);
        if (state == null) return missingBlock(key);
        var block = state.getBlock();
        var fluid = state.getFluidState();
        boolean water = !fluid.isEmpty() && fluid.is(FluidTags.WATER);
        boolean opaque = state.canOcclude() && McTerrain.solid(state);
        boolean air = state.isAir();
        boolean model = state.getRenderShape() == RenderShape.MODEL;
        boolean detail = !opaque && !water && !air && model
                && !state.isCollisionShapeFullBlock(EmptyBlockGetter.INSTANCE, BlockPos.ZERO);
        boolean leaves = block instanceof LeavesBlock || BuiltInRegistries.BLOCK.getKey(block).getPath().endsWith("_leaves");
        boolean vegetation = leaves || block instanceof VegetationBlock;

        TextureAtlasSprite sprite = null;
        int tintKind = water ? 3 : 0;
        int fixedTint = 0xffffff;
        if (model) {
            var stateModel = McQuads.model(models, state);
            if (stateModel != null && stateModel != McQuads.missing(models)) {
                var parts = new ArrayList<BlockStateModelPart>();
                McQuads.collect(models, state, RandomSource.create(42L), 42L, parts);
                var quad = representativeQuad(parts);
                if (quad != null) {
                    var material = McQuads.material(quad);
                    sprite = material.sprite();
                    if (material.isTinted() && material.tintIndex() >= 0) {
                        var tint = McTint.resolve(minecraft, state, material.tintIndex(), water, leaves, vegetation);
                        tintKind = tint.kind();
                        fixedTint = tint.rgb();
                    }
                } else {
                    sprite = McQuads.particle(stateModel);
                }
            }
        }

        int rgba = 0;
        if (sprite != null) {
            var contents = sprite.contents();
            try {
                var mips = ((SpriteContentsAccessor) contents).minecraftUe$getMipImages();
                if (mips != null && mips.length != 0 && mips[0] != null) {
                    var image = mips[0];
                    int width = contents.width(), height = contents.height();
                    int frame = McAtlas.frames(contents)[0];
                    int framesPerRow = image.getWidth() / width;
                    int x = frame % framesPerRow * width;
                    int y = frame / framesPerRow * height;
                    rgba = averageLinearRgba(width * height, i -> McAtlas.pixel(image, x + i % width, y + i / width), fixedTint);
                }
            } catch (RuntimeException failure) {
                LOGGER.debug("Unable to sample clipmap sprite {}", contents.name(), failure);
            }
        }
        if (rgba == 0) {
            int mapColor = state.getMapColor(EmptyBlockGetter.INSTANCE, BlockPos.ZERO).col;
            rgba = averageLinearRgba(1, ignored -> 0xff000000 | mapColor, 0xffffff);
        }
        int packed = sprite == null ? materials.fallback() : materials.forSprite(sprite.contents().name());
        int emissive = Math.max(Math.round(state.getLightEmission() * (255.0f / 15.0f)), packed & 255);
        int flags = (water ? 1 : 0) | (opaque ? 2 : 0) | (air ? 4 : 0) | (detail ? 8 : 0)
                | (vegetation || tintKind == 1 || tintKind == 2 ? 16 : 0);
        return new BridgeWire.ClipmapBlockReply(key, 1, rgba, (packed >>> 16) & 255, emissive, tintKind, flags);
    }

    private static BakedQuad representativeQuad(List<BlockStateModelPart> parts) {
        for (Direction face : FACE_ORDER) {
            BakedQuad best = null;
            float area = -1;
            for (var part : parts) {
                for (int pass = 0; pass < 2; pass++) {
                    for (var quad : part.getQuads(pass == 0 ? face : null)) {
                        if (McQuads.direction(quad) != face) continue;
                        float candidate = ClipmapBlockTextures.quadArea(quad);
                        if (candidate > area) {
                            best = quad;
                            area = candidate;
                        }
                    }
                }
            }
            if (best != null) return best;
        }
        return null;
    }

    // Input pixels are NativeImage ARGB. The reply stores linear RGB and mean coverage as RRGGBBAA.
    static int averageLinearRgba(int count, IntUnaryOperator argb, int tintRgb) {
        double r = 0, g = 0, b = 0;
        long weight = 0;
        for (int i = 0; i < count; i++) {
            int pixel = argb.applyAsInt(i);
            int alpha = pixel >>> 24;
            weight += alpha;
            r += LINEAR[(pixel >>> 16) & 255] * alpha;
            g += LINEAR[(pixel >>> 8) & 255] * alpha;
            b += LINEAR[pixel & 255] * alpha;
        }
        if (weight == 0) return 0;
        double scale = 255.0 / weight;
        return ((int) Math.round(r * scale * LINEAR[(tintRgb >>> 16) & 255]) << 24)
                | ((int) Math.round(g * scale * LINEAR[(tintRgb >>> 8) & 255]) << 16)
                | ((int) Math.round(b * scale * LINEAR[tintRgb & 255]) << 8)
                | (int) Math.max(1, Math.round((double) weight / count));
    }
}
