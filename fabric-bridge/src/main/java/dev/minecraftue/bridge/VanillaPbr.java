package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.resources.Identifier;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Map;

/** Auxiliary maps only. Never apply an authored mask to different artwork with the same ID. */
final class VanillaPbr {
    private static final String PATH = "/assets/minecraft_ue_bridge/vanilla.pbr";
    private static final int EDGE = 64, CHANNELS = 6;
    private static final Map<String, Material> MATERIALS;
    private static final byte[] REVISION;

    static {
        try (var input = VanillaPbr.class.getResourceAsStream(PATH)) {
            if (input == null) throw new IOException("Missing " + PATH);
            var parsed = PbrContainer.read(input, sha256());
            var revision = sha256();
            revision.update(parsed.revision());
            var entries = new HashMap<String, Material>();
            parsed.entries().forEach((name, entry) ->
                    entries.put("block/" + name, new Material(entry.fingerprint(), entry.pixels())));
            for (String file : new String[]{"vanilla-special-01.pbr", "vanilla-special-02.pbr",
                    "vanilla-special-03.pbr", "vanilla-special-delta.pbr", "special-entity-static.pbr",
                    "potent-sulfur.pbr"}) {
                try (var resource = open(file)) {
                    var part = PbrContainer.read(resource, sha256());
                    revision.update(part.revision());
                    for (var row : part.entries().entrySet()) {
                        var entry = row.getValue();
                        if (entries.putIfAbsent("block/" + row.getKey(),
                                new Material(entry.fingerprint(), entry.pixels())) != null)
                            throw new IOException("Duplicate built-in PBR " + row.getKey());
                    }
                }
            }
            if (entries.size() != 1133) throw new IOException("Incomplete static PBR set");
            REVISION = revision.digest();
            MATERIALS = Map.copyOf(entries);
        } catch (IOException failure) {
            throw new UncheckedIOException(failure);
        }
    }

    private VanillaPbr() {}

    static java.io.InputStream open(String file) throws IOException {
        var resource = VanillaPbr.class.getResourceAsStream("/assets/minecraft_ue_bridge/" + file);
        if (resource == null) throw new IOException("Missing PBR resource " + file);
        return new java.io.BufferedInputStream(resource);
    }

    static java.util.Set<String> names() { return MATERIALS.keySet(); }

    static void updateKey(MessageDigest key) {
        SpecialPbr.updateKey(key);
        key.update(REVISION);
    }

    private static byte[] hash(byte[] bytes) {
        return sha256().digest(bytes);
    }

    static MessageDigest sha256() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    static Material match(TerrainAtlas.Sprite sprite) {
        if (!known(sprite.name()) || sprite.width() != sprite.height()
                || sprite.width() != sprite.images()[0].getWidth()) return null;
        return match(sprite.name(), sprite.images()[0]);
    }

    static boolean known(Identifier name) {
        return name.getNamespace().equals("minecraft") && MATERIALS.containsKey(name.getPath());
    }

    static NativeImage expand(NativeImage source) {
        var result = new NativeImage(EDGE, EDGE, false);
        try {
            var input = McAtlas.pixels(source).asIntBuffer();
            var output = McAtlas.pixels(result).asIntBuffer();
            for (int y = 0; y < EDGE; y++) {
                for (int x = 0; x < EDGE; x++) output.put(input.get(y / 4 * 16 + x / 4));
            }
            return result;
        } catch (RuntimeException | Error failure) {
            result.close();
            throw failure;
        }
    }

    static Material match(Identifier name, NativeImage image) {
        if (!known(name)) return null;
        var material = MATERIALS.get(name.getPath());
        int scale = image.getWidth() == EDGE ? 4 : 1;
        int rows = name.getPath().equals("block/magma") ? 48 : 16;
        if (image.getWidth() != 16 * scale || image.getHeight() != rows * scale) return null;
        // Check every pixel, including animation frames and the interiors of expanded texels.
        byte[] rgba = new byte[16 * rows * 4];
        for (int y = 0, i = 0; y < rows; y++) {
            for (int x = 0; x < 16; x++, i += 4) {
                int c = McAtlas.pixel(image, x * scale, y * scale);
                if (scale > 1) {
                    for (int v = 0; v < scale; v++) for (int u = 0; u < scale; u++) {
                        int other = McAtlas.pixel(image, x * scale + u, y * scale + v);
                        if (other != c && ((other | c) >>> 24) != 0) return null;
                    }
                }
                if (c >>> 24 == 0) continue;
                rgba[i] = (byte) (c >> 16);
                rgba[i + 1] = (byte) (c >> 8);
                rgba[i + 2] = (byte) c;
                rgba[i + 3] = (byte) (c >>> 24);
            }
        }
        return Arrays.equals(hash(rgba), material.fingerprint) ? material : null;
    }

    record Material(byte[] fingerprint, byte[] pixels, int sourceW, int sourceH) {
        Material(byte[] fingerprint, byte[] pixels) {
            this(fingerprint, pixels, EDGE, EDGE);
        }
        // The wire format shares one UV layout across all three atlases. Area-filter the
        // master directly to the export level, then let the normal mip builder take over.
        void apply(TerrainMaterialAtlas.Tile normal, TerrainMaterialAtlas.Tile pbr, int width,
                   boolean packNormal, boolean packSpecular) {
            apply(normal, pbr, width, width, packNormal, packSpecular);
        }

        void apply(TerrainMaterialAtlas.Tile normal, TerrainMaterialAtlas.Tile pbr, int width, int height,
                   boolean packNormal, boolean packSpecular) {
            if (width < 1 || height < 1 || sourceW % width != 0 || sourceH % height != 0)
                throw new IllegalArgumentException("Invalid auxiliary map projection");
            int stepX = sourceW / width, stepY = sourceH / height;
            int n = stepX * stepY;
            for (int y = 0, i = 0; y < sourceH; y += stepY) {
                for (int x = 0; x < sourceW; x += stepX, i++) {
                    double nx = 0, ny = 0, nz = 0;
                    int pore = 0, rough = 0, metal = 0, ao = 0;
                    for (int v = y; v < y + stepY; v++) {
                        for (int u = x; u < x + stepX; u++) {
                            int k = (v * sourceW + u) * CHANNELS;
                            double dx = (pixels[k] & 255) / 127.5 - 1;
                            double dy = (pixels[k + 1] & 255) / 127.5 - 1;
                            nx += dx;
                            ny += dy;
                            nz += Math.sqrt(Math.max(0, 1 - dx * dx - dy * dy));
                            pore += pixels[k + 2] & 255;
                            rough += pixels[k + 3] & 255;
                            metal += pixels[k + 4] & 255;
                            ao += pixels[k + 5] & 255;
                        }
                    }
                    int oldNormal = normal.sample(0, i), oldPbr = pbr.sample(0, i);
                    int porosity = packSpecular ? oldNormal >>> 24 : (pore + n/2) / n;
                    int occlusion = packNormal ? oldPbr >>> 24 : (ao + n/2) / n;
                    normal.set(0, i, packNormal ? LabPbr.withPorosity(oldNormal, porosity)
                            : LabPbr.normal(nx, ny, nz, porosity));
                    pbr.set(0, i, packSpecular ? LabPbr.withOcclusion(oldPbr, occlusion)
                            : LabPbr.packed((rough + n/2) / n, (metal + n/2) / n, oldPbr & 255, occlusion));
                }
            }
        }
    }
}
