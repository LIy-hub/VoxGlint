package dev.minecraftue.bridge;

import java.nio.ByteOrder;
import java.nio.IntBuffer;
import java.nio.ByteBuffer;
import com.mojang.blaze3d.platform.NativeImage;
import com.mojang.logging.LogUtils;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.ResourceManager;
import org.slf4j.Logger;

import javax.imageio.ImageIO;
import javax.imageio.stream.FileCacheImageInputStream;
import java.awt.Rectangle;
import java.awt.image.BufferedImage;
import java.awt.image.ColorModel;
import java.awt.image.Raster;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

final class TerrainMaterialAtlas implements AutoCloseable {
    private static final Logger LOGGER = LogUtils.getLogger();
    static final int MATERIAL_REVISION = 18;
    private static final int MIN_WATER_NORMAL_EDGE = 32;
    private static final int MAX_SIDECAR_DECODE_EDGE = 4096;
    private static final long MAX_SOURCE_PIXELS = 1024L * 1024 * 1024;
    private final PixelStore store = new PixelStore();
    private final int fallback;
    private final int fallbackNormal;
    private final List<SpriteMaps> sprites;

    TerrainMaterialAtlas(List<TerrainAtlas.Sprite> albedoSprites, ResourceManager resources, int mipCount,
                         TerrainReliefSettings relief) {
        this(albedoSprites, resources, mipCount, relief, 0);
    }

    TerrainMaterialAtlas(List<TerrainAtlas.Sprite> albedoSprites, ResourceManager resources, int mipCount,
                         TerrainReliefSettings relief, int scaleShift) {
        long started = System.nanoTime();
        var defaults = TerrainMaterials.load();
        fallback = defaults.fallback();
        fallbackNormal = defaults.fallbackNormal();
        var prepared = new ArrayList<SpriteMaps>(albedoSprites.size());
        var byName = new HashMap<Identifier, TerrainAtlas.Sprite>();
        for (var sprite : albedoSprites) byName.put(sprite.name(), sprite);
        int normalCount = 0;
        int specularCount = 0;
        int gradientCount = 0;
        int builtinCount = 0, nativeCount = 0, animatedCount = 0;
        try {
            for (var sprite : albedoSprites) {
                int defaultPbr = defaults.forSprite(sprite.name());
                int defaultPorosity = defaults.porosityForSprite(sprite.name());
                if (isSidecarSprite(sprite.name(), byName)) {
                    prepared.add(new SpriteBuilder(sprite, mipCount, scaleShift, defaultPbr, defaultPorosity).finish());
                    continue;
                }
                var maps = new SpriteBuilder(sprite, mipCount, scaleShift, defaultPbr, defaultPorosity);
                try {
                    boolean packNormal = maps.readNormals(resources);
                    var builtin = VanillaPbr.match(sprite);
                    if (builtin == null) {
                        var extra = SpecialPbr.match(sprite, resources);
                        if (extra != null) {
                            builtin = extra.first(sprite);
                            if (extra.animated()) animatedCount++;
                            else nativeCount++;
                        }
                    }
                    if (packNormal) normalCount++;
                    else if (builtin == null && relief.strengthPercent() > 0 && !maps.water && maps.generateNormals(relief)) {
                        gradientCount++;
                    }
                    boolean packSpecular = maps.readSpecular(resources);
                    if (packSpecular) specularCount++;
                    if (builtin != null && !(packNormal && packSpecular)) {
                        maps.ensureNormalPixels();
                        maps.ensurePbrPixels();
                        builtin.apply(maps.normal, maps.pbr, maps.tileW, maps.tileH, packNormal, packSpecular);
                        builtinCount++;
                    }
                    if (!packSpecular) maps.applyBuiltinEmission(byName);
                    prepared.add(maps.finish());
                } catch (RuntimeException failure) {
                    LOGGER.warn("Falling back to default materials for sprite {}: {}", sprite.name(), failure.toString());
                    prepared.add(new SpriteBuilder(sprite, mipCount, scaleShift, defaultPbr, defaultPorosity).finish());
                }
            }
        } catch (RuntimeException | Error failure) {
            close();
            throw failure;
        }
        sprites = List.copyOf(prepared);
        LOGGER.info("Special PBR matched native={} animated={}", nativeCount, animatedCount);
        LOGGER.info("Minecraft UE terrain materials: {} sprites, {} LabPBR normals, {} LabPBR specular maps, "
                        + "{} gradient normals, {} built-in PBR, {} ms", sprites.size(), normalCount, specularCount,
                gradientCount, builtinCount,
                (System.nanoTime() - started) / 1_000_000L);
    }

    static boolean isSidecarSprite(Identifier name, Map<Identifier, ?> byName) {
        String path = name.getPath();
        if (path.length() > 2 && (path.endsWith("_n") || path.endsWith("_s"))) {
            return byName.containsKey(name.withPath(path.substring(0, path.length() - 2)));
        }
        return false;
    }

    int fill(int type) {
        return type == BridgeWire.NORMAL_ATLAS_ROWS ? fallbackNormal : fallback;
    }

    Tile tile(int type, int index) {
        SpriteMaps sprite = sprites.get(index);
        return type == BridgeWire.NORMAL_ATLAS_ROWS ? sprite.normal() : sprite.pbr();
    }

    @Override
    public void close() {
        store.close();
    }

    private final class SpriteBuilder {
        private final TerrainAtlas.Sprite sprite;
        private final int mipCount;
        private final int scaleShift;
        private final int tileW;
        private final int tileH;
        private final int defaultPorosity;
        private final boolean water;
        private Tile normal;
        private Tile pbr;

        private SpriteBuilder(TerrainAtlas.Sprite sprite, int mipCount, int scaleShift, int fallback, int defaultPorosity) {
            this.sprite = sprite;
            this.mipCount = mipCount;
            this.scaleShift = scaleShift;
            this.tileW = Math.max(1, sprite.width() >> scaleShift);
            this.tileH = Math.max(1, sprite.height() >> scaleShift);
            this.defaultPorosity = defaultPorosity;
            this.water = sprite.name().getNamespace().equals("minecraft") &&
                    switch (sprite.name().getPath()) {
                        case "block/water_still", "block/water_flow", "block/water_overlay" -> true;
                        default -> false;
                    };
            this.normal = new Tile(LabPbr.withPorosity(LabPbr.FLAT_NORMAL, defaultPorosity), null);
            this.pbr = new Tile(fallback, null);
        }

        boolean readNormals(ResourceManager resources) {
            if (water && Math.min(sprite.width(), sprite.height()) < MIN_WATER_NORMAL_EDGE) {
                return false;
            }
            var input = readSidecar(resources, sprite, "_n", tileW, tileH);
            if (input == null || (water && input.sourceMinEdge < MIN_WATER_NORMAL_EDGE)) {
                return false;
            }
            normal = allocate(normal.fill());
            int next = 0;
            for (int y = 0; y < tileH; y++) {
                for (int x = 0; x < tileW; x++, next++) {
                    var sample = input.sample(tileW, tileH, x, y, true);
                    normal.set(0, next, LabPbr.withPorosity(sample.packed(), defaultPorosity));
                    if (sample.occlusion() != pbr.fill() >>> 24) {
                        ensurePbrPixels();
                        pbr.set(0, next, LabPbr.withOcclusion(pbr.fill(), sample.occlusion()));
                    }
                }
            }
            return true;
        }

        boolean readSpecular(ResourceManager resources) {
            var input = readSidecar(resources, sprite, "_s", tileW, tileH);
            if (input == null) {
                return false;
            }
            ensurePbrPixels();
            int next = 0;
            for (int y = 0; y < tileH; y++) {
                for (int x = 0; x < tileW; x++, next++) {
                    int packed = input.sample(tileW, tileH, x, y, false).packed();
                    pbr.set(0, next, LabPbr.withOcclusion(packed, pbr.sample(0, next) >>> 24));
                    int porosity = packed >>> 24;
                    int priorNormal = normal.sample(0, next);
                    if (porosity != (priorNormal >>> 24)) {
                        ensureNormalPixels();
                        normal.set(0, next, LabPbr.withPorosity(priorNormal, porosity));
                    }
                }
            }
            return true;
        }

        void applyBuiltinEmission(Map<Identifier, TerrainAtlas.Sprite> byName) {
            var rule = TextureEmission.rule(sprite.name());
            if (rule != null) {
                String other = TextureEmission.companion(sprite.name().getPath(), rule);
                var off = rule == TextureEmission.Rule.ORE ? OreEmission.host(sprite, byName) :
                        other == null ? null : byName.get(sprite.name().withPath(other));
                byte[] weights = TextureEmission.gate(sprite, rule, off);
                ensurePbrPixels();
                if (scaleShift == 0 && tileW == sprite.width() && tileH == sprite.height()) {
                    for (int i = 0; i < weights.length; i++) {
                        pbr.set(0, i, (pbr.sample(0, i) & 0xffffff00) | Byte.toUnsignedInt(weights[i]));
                    }
                } else {
                    int srcW = sprite.width();
                    int srcH = sprite.height();
                    for (int y = 0, dst = 0; y < tileH; y++) {
                        int sy0 = (y * srcH) / tileH;
                        int sy1 = Math.min(srcH, Math.max(sy0 + 1, ((y + 1) * srcH + tileH - 1) / tileH));
                        for (int x = 0; x < tileW; x++, dst++) {
                            int sx0 = (x * srcW) / tileW;
                            int sx1 = Math.min(srcW, Math.max(sx0 + 1, ((x + 1) * srcW + tileW - 1) / tileW));
                            int sum = 0;
                            int count = 0;
                            for (int sy = sy0; sy < sy1; sy++) {
                                for (int sx = sx0; sx < sx1; sx++) {
                                    sum += Byte.toUnsignedInt(weights[sy * srcW + sx]);
                                    count++;
                                }
                            }
                            int avg = count > 0 ? (sum + count / 2) / count : 0;
                            pbr.set(0, dst, (pbr.sample(0, dst) & 0xffffff00) | avg);
                        }
                    }
                }
                return;
            }
            var pattern = TerrainEmission.builtinPattern(sprite.name());
            if (pattern == null) {
                return;
            }
            var mask = pattern.stableMask(sprite);
            if (mask == null) {
                return;
            }
            ensurePbrPixels();
            if (scaleShift == 0 && tileW == sprite.width() && tileH == sprite.height()) {
                for (int i = 0; i < sprite.width() * sprite.height(); i++) {
                    if (!mask.get(i)) {
                        pbr.set(0, i, pbr.sample(0, i) & 0xffffff00);
                    }
                }
            } else {
                int srcW = sprite.width();
                int srcH = sprite.height();
                for (int y = 0, dst = 0; y < tileH; y++) {
                    int sy0 = (y * srcH) / tileH;
                    int sy1 = Math.min(srcH, Math.max(sy0 + 1, ((y + 1) * srcH + tileH - 1) / tileH));
                    for (int x = 0; x < tileW; x++, dst++) {
                        int sx0 = (x * srcW) / tileW;
                        int sx1 = Math.min(srcW, Math.max(sx0 + 1, ((x + 1) * srcW + tileW - 1) / tileW));
                        int lit = 0;
                        int count = 0;
                        for (int sy = sy0; sy < sy1; sy++) {
                            for (int sx = sx0; sx < sx1; sx++) {
                                if (mask.get(sy * srcW + sx)) {
                                    lit++;
                                }
                                count++;
                            }
                        }
                        int base = pbr.sample(0, dst);
                        if (lit == 0) {
                            pbr.set(0, dst, base & 0xffffff00);
                        } else if (lit < count) {
                            int scaled = ((base & 255) * lit + count / 2) / count;
                            pbr.set(0, dst, (base & 0xffffff00) | scaled);
                        }
                    }
                }
            }
        }

        boolean generateNormals(TerrainReliefSettings relief) {
            double strength = reliefStrength(sprite.name().getPath()) * (relief.strengthPercent() / 100.0);
            if (strength == 0.0 || sprite.frames().length > 1) {
                return false;
            }
            NativeImage source = sprite.images()[0];
            int left = sprite.frameX();
            int top = sprite.frameY();
            int srcW = sprite.width();
            int srcH = sprite.height();
            int right = Math.min(source.getWidth() - 1, left + srcW - 1);
            int bottom = Math.min(source.getHeight() - 1, top + srcH - 1);
            if (left > right || top > bottom) {
                return false;
            }
            for (int y = top; y <= bottom; y++) {
                for (int x = left; x <= right; x++) {
                    if ((McAtlas.pixel(source, x, y) >>> 24) != 255) {
                        return false;
                    }
                }
            }

            double deadZone = relief.thresholdTenthsPercent() / 1000.0;
            double maxSlope = Math.tan(Math.toRadians(relief.maxTiltDegrees()));
            int next = 0;
            for (int ty = 0; ty < tileH; ty++) {
                int y = top + (tileH == srcH ? ty : Math.min(srcH - 1, (int) ((2L * ty + 1) * srcH / (2L * tileH))));
                int above = Math.max(top, y - (tileH == srcH ? 1 : Math.max(1, srcH / tileH)));
                int below = Math.min(bottom, y + (tileH == srcH ? 1 : Math.max(1, srcH / tileH)));
                for (int tx = 0; tx < tileW; tx++, next++) {
                    int x = left + (tileW == srcW ? tx : Math.min(srcW - 1, (int) ((2L * tx + 1) * srcW / (2L * tileW))));
                    int before = Math.max(left, x - (tileW == srcW ? 1 : Math.max(1, srcW / tileW)));
                    int after = Math.min(right, x + (tileW == srcW ? 1 : Math.max(1, srcW / tileW)));
                    double upperLeft = luma(McAtlas.pixel(source, before, above));
                    double upperRight = luma(McAtlas.pixel(source, after, above));
                    double lowerLeft = luma(McAtlas.pixel(source, before, below));
                    double lowerRight = luma(McAtlas.pixel(source, after, below));
                    // Sobel smooths across the gradient, so isolated color flecks produce less relief.
                    double dx = (upperLeft + 2.0 * luma(McAtlas.pixel(source, before, y)) + lowerLeft
                            - upperRight - 2.0 * luma(McAtlas.pixel(source, after, y)) - lowerRight) * 0.25;
                    double dy = (upperLeft + 2.0 * luma(McAtlas.pixel(source, x, above)) + upperRight
                            - lowerLeft - 2.0 * luma(McAtlas.pixel(source, x, below)) - lowerRight) * 0.25;
                    dx = reliefSlope(dx, deadZone) * strength;
                    dy = reliefSlope(dy, deadZone) * strength;
                    if (dx == 0.0 && dy == 0.0) {
                        continue;
                    }
                    double slope = Math.sqrt(dx * dx + dy * dy);
                    double scale = Math.min(1.0, maxSlope / slope);
                    ensureNormalPixels();
                    normal.set(0, next, LabPbr.normal(dx * scale, dy * scale, 1.0, defaultPorosity));
                }
            }
            return normal.mips() != null;
        }

        private void ensureNormalPixels() {
            if (normal.mips() == null) {
                normal = allocate(normal.fill());
                for (int i = 0; i < tileW * tileH; i++) {
                    normal.set(0, i, normal.fill());
                }
            }
        }

        private void ensurePbrPixels() {
            if (pbr.mips() == null) {
                pbr = allocate(pbr.fill());
                for (int i = 0; i < tileW * tileH; i++) {
                    pbr.set(0, i, pbr.fill());
                }
            }
        }

        private Tile allocate(int fill) {
            var levels = new IntBuffer[mipCount];
            for (int mip = 0; mip < mipCount; mip++) {
                int w = Math.max(1, tileW >> mip);
                int h = Math.max(1, tileH >> mip);
                levels[mip] = store.allocate(w * h);
            }
            return new Tile(fill, levels);
        }

        private SpriteMaps finish() {
            if (normal.mips() != null) {
                generateMips(normal, true);
            }
            if (pbr.mips() != null) {
                generateMips(pbr, false);
            }
            return new SpriteMaps(normal, pbr);
        }

        private void generateMips(Tile tile, boolean isNormal) {
            for (int mip = 1; mip < mipCount; mip++) {
                int width = Math.max(1, tileW >> mip);
                int height = Math.max(1, tileH >> mip);
                int prevW = Math.max(1, tileW >> (mip - 1));
                int prevH = Math.max(1, tileH >> (mip - 1));
                for (int y = 0; y < height; y++) {
                    int sy0 = Math.min(y * 2, prevH - 1);
                    int sy1 = Math.min(sy0 + 1, prevH - 1);
                    for (int x = 0; x < width; x++) {
                        int sx0 = Math.min(x * 2, prevW - 1);
                        int sx1 = Math.min(sx0 + 1, prevW - 1);
                        int a = tile.sample(mip - 1, sy0 * prevW + sx0);
                        int b = tile.sample(mip - 1, sy0 * prevW + sx1);
                        int c = tile.sample(mip - 1, sy1 * prevW + sx0);
                        int d = tile.sample(mip - 1, sy1 * prevW + sx1);
                        tile.set(mip, y * width + x,
                                isNormal ? LabPbr.averageNormal(a, b, c, d) : LabPbr.averagePacked(a, b, c, d));
                    }
                }
            }
        }
    }

    private static double reliefStrength(String path) {
        if (path.equals("block/grass_block_top") || path.endsWith("_leaves")) {
            return 0.0;
        }
        if (path.endsWith("cobblestone") || path.equals("block/cobbled_deepslate") || path.endsWith("bricks")) {
            return 1.8;
        }
        if (path.endsWith("_planks")) {
            return 1.5;
        }
        return 0.65;
    }

    private static double reliefSlope(double gradient, double deadZone) {
        return Math.copySign(Math.max(0.0, Math.abs(gradient) - deadZone), gradient);
    }

    private static double luma(int pixel) {
        return (0.2126 * ((pixel >>> 16) & 255) + 0.7152 * ((pixel >>> 8) & 255) + 0.0722 * (pixel & 255)) / 255.0;
    }

    static Identifier sidecarPath(Identifier sprite, String suffix) {
        return sprite.withPrefix("textures/").withSuffix(suffix + ".png");
    }

    private static BufferedSidecar readSidecar(ResourceManager resources, TerrainAtlas.Sprite sprite, String suffix,
                                               int targetW, int targetH) {
        var path = sidecarPath(sprite.name(), suffix);
        var resource = resources.getResource(path).orElse(null);
        if (resource == null) {
            return null;
        }
        var png = ImageIO.getImageReadersByFormatName("PNG").next();
        try (var input = resource.open(); var cached = new FileCacheImageInputStream(input, null)) {
            // Read the PNG data channels without applying image metadata or allocating every animation frame.
            png.setInput(cached, true, true);
            int width = png.getWidth(0);
            int height = png.getHeight(0);
            if (width <= 0 || height <= 0 || width > 65536 || height > 262144 || (long) width * height > MAX_SOURCE_PIXELS) {
                throw new IOException("PNG exceeds supported material image size: " + width + "x" + height);
            }
            Rectangle frame = frameRegion(sprite, width, height);
            var params = png.getDefaultReadParam();
            params.setSourceRegion(frame);
            boolean boundedBox = Math.max(frame.width, frame.height) <= MAX_SIDECAR_DECODE_EDGE;
            if (!boundedBox) {
                int strideX = BridgeMath.ceilDiv(frame.width, Math.min(targetW, MAX_SIDECAR_DECODE_EDGE));
                int strideY = BridgeMath.ceilDiv(frame.height, Math.min(targetH, MAX_SIDECAR_DECODE_EDGE));
                params.setSourceSubsampling(strideX, strideY, strideX / 2, strideY / 2);
            }
            return new BufferedSidecar(png.read(0, params), Math.min(frame.width, frame.height),
                    boundedBox && (frame.width > targetW || frame.height > targetH));
        } catch (IOException | RuntimeException failure) {
            LOGGER.warn("Ignoring terrain sidecar {} from {}: {}", path, resource.sourcePackId(), failure.toString());
            return null;
        } finally {
            png.dispose();
        }
    }

    static Rectangle frameRegion(TerrainAtlas.Sprite sprite, int width, int height) throws IOException {
        if (width <= 0 || height <= 0) {
            throw new IOException("PNG has invalid dimensions: " + width + "x" + height);
        }
        NativeImage source = sprite.images()[0];
        int spriteW = Math.max(1, sprite.width());
        int spriteH = Math.max(1, sprite.height());
        int columns = Math.max(1, source.getWidth() / spriteW);
        int rows = Math.max(1, source.getHeight() / spriteH);
        if (width % columns == 0 && height % rows == 0 && sameAspect(width, height, source.getWidth(), source.getHeight())) {
            int frameWidth = Math.max(1, width / columns);
            int frameHeight = Math.max(1, height / rows);
            int rx = BridgeMath.clamp((sprite.frameX() / spriteW) * frameWidth, 0, Math.max(0, width - frameWidth));
            int ry = BridgeMath.clamp((sprite.frameY() / spriteH) * frameHeight, 0, Math.max(0, height - frameHeight));
            return new Rectangle(rx, ry, frameWidth, frameHeight);
        }
        if (sameAspect(width, height, spriteW, spriteH)) {
            return new Rectangle(0, 0, width, height);
        }
        // Vertical animated strip with a different frame count than the albedo sheet.
        if (height > width) {
            int expectedFrameH = (int) Math.round((double) width * spriteH / spriteW);
            if (expectedFrameH > 0 && height >= expectedFrameH * 2) {
                int stripFrames = Math.max(1, Math.round((float) height / expectedFrameH));
                if (Math.abs(height - stripFrames * expectedFrameH) <= 2) {
                    int frameIndex = (sprite.frameY() / spriteH) % stripFrames;
                    int ry = BridgeMath.clamp(frameIndex * expectedFrameH, 0, height - 1);
                    int rh = Math.max(1, Math.min(expectedFrameH, height - ry));
                    return new Rectangle(0, ry, width, rh);
                }
            }
        }
        // General fallback (e.g., off-by-one odd dimensions like 32x33): sample the full texture proportionally.
        return new Rectangle(0, 0, width, height);
    }

    private static boolean sameAspect(int width, int height, int otherWidth, int otherHeight) {
        return (long) width * otherHeight == (long) height * otherWidth;
    }

    private static final class BufferedSidecar {
        private final Raster raster;
        private final ColorModel colors;
        private final int[] components;
        private final int[] maxima;
        private final int sourceMinEdge;
        private final boolean boxFilter;
        private Object pixel;

        private BufferedSidecar(BufferedImage image, int sourceMinEdge, boolean boxFilter) {
            raster = image.getRaster();
            colors = image.getColorModel();
            this.sourceMinEdge = sourceMinEdge;
            this.boxFilter = boxFilter;
            components = new int[colors.getNumComponents()];
            maxima = colors.getComponentSize();
            for (int i = 0; i < maxima.length; i++) {
                maxima[i] = Math.max(1, (1 << maxima[i]) - 1);
            }
        }

        LabPbr.BoxSample sample(int targetW, int targetH, int x, int y, boolean normals) {
            int width = raster.getWidth(), height = raster.getHeight();
            if (boxFilter) {
                return LabPbr.sampleBox(this::texel, width, height, targetW, targetH, x, y, normals);
            }
            int raw = texel(LabPbr.center(x, width, targetW), LabPbr.center(y, height, targetH));
            return normals ? new LabPbr.BoxSample(LabPbr.decodeNormal(raw), raw & 255)
                    : new LabPbr.BoxSample(LabPbr.decodePacked(raw), 255);
        }

        private int texel(int sourceX, int sourceY) {
            pixel = raster.getDataElements(sourceX, sourceY, pixel);
            // Read numeric data channels, including grayscale textures, without color-space conversion.
            colors.getComponents(pixel, components, 0);
            int red = channel(0);
            boolean grayscale = colors.getNumColorComponents() == 1;
            return LabPbr.packed(red, grayscale ? red : channel(1), grayscale ? red : channel(2),
                    colors.hasAlpha() ? channel(colors.getNumColorComponents()) : 255);
        }

        private int channel(int component) {
            int max = maxima[component];
            return (components[component] * 255 + max / 2) / max;
        }
    }

    private record SpriteMaps(Tile normal, Tile pbr) {}

    record Tile(int fill, IntBuffer[] mips) {
        int sample(int mip, int index) {
            return mips == null ? fill : mips[mip].get(index);
        }

        void set(int mip, int index, int pixel) {
            mips[mip].put(index, pixel);
        }
    }

    /** Default tiles consume no pixel arrays. Large packs spill decoded tiles to a temporary file. */
    private static final class PixelStore implements AutoCloseable {
        private static final long HEAP_BYTES = 64L * 1024 * 1024;
        private static final long MAPPING_BYTES = 32L * 1024 * 1024;
        private long heapBytes;
        private long fileOffset;
        private long mappingOffset;
        private AtlasMappings mappings;
        private ByteBuffer mapping;
        private FileChannel file;

        IntBuffer allocate(int pixels) {
            long bytes = (long) pixels * Integer.BYTES;
            if (heapBytes + bytes <= HEAP_BYTES) {
                heapBytes += bytes;
                return IntBuffer.allocate(pixels);
            }
            try {
                if (file == null) {
                    var scratch = Files.createTempFile("minecraft-ue-terrain-", ".pixels");
                    try {
                        file = FileChannel.open(scratch, StandardOpenOption.READ, StandardOpenOption.WRITE,
                                StandardOpenOption.DELETE_ON_CLOSE);
                    } catch (IOException failure) {
                        Files.deleteIfExists(scratch);
                        throw failure;
                    }
                    mappings = new AtlasMappings();
                }
                if (mapping == null || mappingOffset + bytes > mapping.capacity()) {
                    long capacity = Math.max(bytes, MAPPING_BYTES);
                    mapping = mappings.map(file, FileChannel.MapMode.READ_WRITE, fileOffset, capacity);
                    fileOffset += capacity;
                    mappingOffset = 0;
                }
                var slice = mapping.slice(Math.toIntExact(mappingOffset), Math.toIntExact(bytes))
                        .order(ByteOrder.nativeOrder()).asIntBuffer();
                mappingOffset += bytes;
                return slice;
            } catch (IOException failure) {
                throw new UncheckedIOException("Could not allocate terrain material scratch data", failure);
            }
        }

        @Override
        public void close() {
            if (mappings != null) {
                mappings.close();
                mappings = null;
                mapping = null;
            }
            if (file != null) {
                try {
                    file.close();
                } catch (IOException failure) {
                    LOGGER.warn("Could not close terrain material scratch data", failure);
                }
                file = null;
            }
        }
    }
}
