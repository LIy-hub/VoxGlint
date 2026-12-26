package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import it.unimi.dsi.fastutil.ints.IntArrayList;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.tags.FluidTags;
import net.minecraft.world.level.BlockAndLightGetter;
import net.minecraft.world.level.BlockGetter;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.RenderShape;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.phys.shapes.VoxelShape;

import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.IdentityHashMap;

/** Optional VXG1 section tail. Captured on the same worker and from the same region as the mesh. */
final class SectionVoxels {
    static final int MAGIC = 0x56584731;
    static final int CELLS = 4096, SHAPE_WORDS = 2048, MAX_BOXES = 32;
    static final int OCCUPIED = 1 << 30, LAVA = 1 << 29, FILTER = 1 << 28, SHAPE = 1 << 31;
    static final int SHAPE_LIGHT = 1 << 19;

    // The encoded tail owns its bytes. Workers can reuse this 16 KiB staging
    // array as soon as packRuns returns, even while the previous mesh is queued.
    private static final ThreadLocal<int[]> STAGING = ThreadLocal.withInitial(() -> new int[CELLS]);

    // Optional worker-side timings. A capture includes reading the region and
    // packing the VXG1 tail, excluding the regular mesh, queue and socket time.
    private static final boolean PROFILE = Boolean.getBoolean("minecraftue.profileVoxels");
    private static final CaptureStats SOLID_STATS = PROFILE ? new CaptureStats("blocks") : null;
    private static final CaptureStats AIR_STATS = PROFILE ? new CaptureStats("air") : null;

    private static final class CaptureStats {
        private final String kind;
        private final long[] elapsed = new long[256];
        private int index, bytes;
        private long total;

        private CaptureStats(String kind) { this.kind = kind; }

        synchronized void record(long nanos, ByteBuffer payload) {
            elapsed[index++] = nanos;
            total += nanos;
            if (payload != null) bytes += payload.remaining();
            if (index < elapsed.length) return;
            Arrays.sort(elapsed);
            LogUtils.getLogger().info("VXG1 capture kind={} count={} bytes={} totalNs={} p50Ns={} p95Ns={}",
                    kind, index, bytes, total, elapsed[127], elapsed[243]);
            index = bytes = 0;
            total = 0;
        }
    }

    private final IntArrayList shapes = new IntArrayList();
    private final IdentityHashMap<BlockState, Material> materials = new IdentityHashMap<>();
    private final BlockGetter region;
    private final GlassFilterMaterials filters;

    private SectionVoxels(BlockGetter region, GlassFilterMaterials filters) {
        this.region = region;
        this.filters = filters;
    }

    static ByteBuffer capture(SectionPos section, BlockGetter region, GlassFilterMaterials filters) {
        return capture(section, region, filters, null);
    }

    static ByteBuffer capture(SectionPos section, BlockGetter region, GlassFilterMaterials filters, SectionCapture capture) {
        long start = PROFILE ? System.nanoTime() : 0;
        var out = new SectionVoxels(region, filters).encode(section, capture);
        if (PROFILE) SOLID_STATS.record(System.nanoTime() - start, out);
        return out;
    }

    // A large enclosed space can contain entire 16³ air sections. Treating those as
    // unbounded sky makes rays that end in a cave pick up noon irradiance.
    static boolean hasAirLight(SectionPos section, Level level) {
        var light = level.getLightEngine();
        if (level.dimensionType().hasSkyLight()) {
            DataLayer sky = light.getLayerListener(LightLayer.SKY).getDataLayerData(section);
            if (sky == null) return false; // Unknown, not a completely dark sky.
            if (!sky.isDefinitelyFilledWith(15)) return true;
        }
        DataLayer block = light.getLayerListener(LightLayer.BLOCK).getDataLayerData(section);
        return block != null && !block.isDefinitelyFilledWith(0);
    }

    static ByteBuffer captureAir(SectionPos section, Level level) {
        long start = PROFILE ? System.nanoTime() : 0;
        var light = level.getLightEngine();
        boolean skylit = level.dimensionType().hasSkyLight();
        var out = encodeAir(skylit, skylit ? light.getLayerListener(LightLayer.SKY).getDataLayerData(section) : null,
                light.getLayerListener(LightLayer.BLOCK).getDataLayerData(section));
        if (PROFILE) AIR_STATS.record(System.nanoTime() - start, out);
        return out;
    }

    static ByteBuffer encodeAir(boolean skylit, DataLayer sky, DataLayer block) {
        if (skylit && sky == null) return null;
        // Block light can cross an empty section boundary even in a dimension
        // without a sky layer (such as the Nether), or in full daylight.
        int empty = skylit ? 15 : 0;
        if ((!skylit || sky.isDefinitelyHomogenous()) && (block == null || block.isDefinitelyHomogenous())) {
            int value = (skylit ? sky.get(0, 0, 0) : 0) | (block == null ? 0 : block.get(0, 0, 0) << 4);
            if (value == empty) return null;
            return ByteBuffer.allocate(14).putInt(MAGIC).putShort((short) 1).putShort((short) 0)
                    .putShort((short) CELLS).putInt(value).flip();
        }
        int[] cells = STAGING.get(); // Every cell below is overwritten, including unlit air.
        int runs = 0;
        for (int i = 0; i < CELLS; ++i) {
            int x = i & 15, y = i >>> 8, z = (i >>> 4) & 15;
            cells[i] = (skylit ? sky.get(x, y, z) : 0) | (block == null ? 0 : block.get(x, y, z) << 4);
            if (i == 0 || cells[i] != cells[i - 1]) ++runs;
        }
        return runs == 1 && cells[0] == empty ? null : packRuns(cells, runs, null);
    }

    private ByteBuffer encode(SectionPos section, SectionCapture capture) {
        BlockPos.MutableBlockPos pos = new BlockPos.MutableBlockPos();
        BlockAndLightGetter lighting = region instanceof BlockAndLightGetter getter ? getter : null;
        int[] cells = STAGING.get();
        Arrays.fill(cells, 0); // writeVoxelEmission is sparse. Never carry light into the next section.
        if (capture != null) capture.writeVoxelEmission(cells);
        int runs = 0;
        for (int i = 0; i < CELLS; ++i) {
            pos.set(section.minBlockX() + (i & 15), section.minBlockY() + (i >>> 8),
                    section.minBlockZ() + ((i >>> 4) & 15));
            BlockState state = region.getBlockState(pos);
            int value = state.isAir() ? 0 : cell(state, pos, cells[i]);
            if ((value == 0 || (value & SHAPE) != 0) && lighting != null) {
                value = withLight(value, lighting.getBrightness(LightLayer.SKY, pos),
                        lighting.getBrightness(LightLayer.BLOCK, pos));
            }
            cells[i] = value;
            if (i == 0 || value != cells[i - 1]) ++runs;
        }
        return packRuns(cells, runs, shapes);
    }

    // The unoccupied portion of a shape can have light even in a cell whose
    // geometry is shared across the section. Keep that light on the cell.
    static int withLight(int value, int sky, int block) {
        int light = (sky & 15) | ((block & 15) << 4);
        return value == 0 ? light : value | SHAPE_LIGHT | (light << 11);
    }

    private static ByteBuffer packRuns(int[] cells, int runs, IntArrayList shapes) {
        int words = shapes == null ? 0 : shapes.size();
        ByteBuffer result = ByteBuffer.allocate(8 + runs * 6 + words * 4);
        result.putInt(MAGIC).putShort((short) runs).putShort((short) words);
        for (int first = 0; first < CELLS;) {
            int next = first + 1;
            while (next < CELLS && cells[first] == cells[next]) ++next;
            result.putShort((short) (next - first)).putInt(cells[first]);
            first = next;
        }
        for (int i = 0; i < words; ++i) result.putInt(shapes.getInt(i));
        return result.flip();
    }

    private int cell(BlockState state, BlockPos pos, int emission) {
        Material material = materials.get(state);
        if (material == null) {
            material = new Material(pigment(state, pos));
            materials.put(state, material);
        }
        int word = material.word;
        // Invisible Minecraft light blocks contribute to the native light field.
        // Giving them a luminous unit cube would also create a new opaque wall.
        if ((word & LAVA) == 0 && state.getRenderShape() == RenderShape.INVISIBLE) return 0;
        if (emission != 0 && (word & (FILTER | LAVA)) == 0) word = OCCUPIED | emission;
        if (word == 0 || McTerrain.solid(state, region, pos)) return word;
        if ((word & LAVA) != 0) {
            int height = quantize(state.getFluidState().getHeight(region, pos));
            if (height >= 128 || height == 0) return word;
            if (material.height != height) {
                material.height = height;
                material.value = storeBox(word, 0, pack(128, height, 128));
            }
            return material.value;
        }
        // Connected fences, doors and slabs must use the actual state/position. Shape identity
        // is only used after asking Minecraft, so dynamic block shapes remain position dependent.
        VoxelShape shape = state.getShape(region, pos);
        if (shape == material.shape && word == material.shapeWord) return material.value;
        material.shape = shape;
        material.shapeWord = word;
        if (shape.isEmpty()) return material.value = 0;
        if (Block.isShapeFullBlock(shape)) return material.value = word;
        int start = shapes.size();
        if (start + 4 > SHAPE_WORDS) return material.value = word;
        shapes.add(word);
        shapes.add(0);
        shape.forAllBoxes((x0, y0, z0, x1, y1, z1) -> {
            if (shapes.size() > start + 2 + MAX_BOXES * 2) return;
            int ax = quantize(x0), ay = quantize(y0), az = quantize(z0);
            int bx = quantize(x1), by = quantize(y1), bz = quantize(z1);
            if (ax >= bx || ay >= by || az >= bz) return;
            shapes.add(pack(ax, ay, az));
            shapes.add(pack(bx, by, bz));
        });
        int count = (shapes.size() - start - 2) / 2;
        if (count == 0 || count > MAX_BOXES || shapes.size() > SHAPE_WORDS) {
            shapes.size(start);
            return material.value = word; // Conservative full block for pathological modded shapes.
        }
        shapes.set(start + 1, count);
        return material.value = SHAPE | start;
    }

    private int storeBox(int word, int min, int max) {
        if (shapes.size() + 4 > SHAPE_WORDS) return word;
        int start = shapes.size();
        shapes.add(word);
        shapes.add(1);
        shapes.add(min);
        shapes.add(max);
        return SHAPE | start;
    }

    private int pigment(BlockState state, BlockPos pos) {
        if (state.getFluidState().is(FluidTags.LAVA)) return OCCUPIED | LAVA | 0x0fff692d;
        int emission = BridgeMath.clamp(state.getLightEmission(), 0, 15);
        if (emission != 0) return OCCUPIED | (emission << 24) | SectionCapture.lightColor(state);
        if (state.getRenderShape() == RenderShape.INVISIBLE || SectionCapture.isVegetation(state)) return 0;
        var glass = filters.forState(state);
        if (glass != null) return filterWord(glass);
        if (state.is(Blocks.GLASS) || state.is(Blocks.GLASS_PANE)) return OCCUPIED | FILTER | 0xf7fbff;
        if (SectionCapture.isFoliage(state)) return OCCUPIED | FILTER | 0x66864a;
        int color = state.getMapColor(region, pos).col & 0xffffff;
        return OCCUPIED | (color == 0 ? 0x858585 : color);
    }

    static int filterWord(GlassFilterMaterials.Material glass) {
        // Store the transmittance over a power-of-two reference length. Converting a
        // 1/8 pane to a unit block first would quantize e.g. 0.24^8 to zero.
        int exponent = BridgeMath.clamp(-Math.getExponent(glass.thickness()), -7, 8);
        double power = Math.scalb(1.0, -exponent) / glass.thickness();
        int scale = exponent >= 0 ? exponent : 8 - exponent;
        return OCCUPIED | FILTER | (scale << 24) | (transmission(glass.red(), power) << 16)
                | (transmission(glass.green(), power) << 8) | transmission(glass.blue(), power);
    }

    private static int transmission(float t, double power) {
        return (int) Math.round(255 * Math.pow(t, power));
    }

    private static int quantize(double value) {
        return BridgeMath.clamp(Math.round(value * 128), 0, 128);
    }

    private static int pack(int x, int y, int z) {
        return x | (y << 8) | (z << 16);
    }

    private static final class Material {
        final int word;
        VoxelShape shape;
        int shapeWord;
        int value;
        int height = -1;

        Material(int word) { this.word = word; }
    }
}
