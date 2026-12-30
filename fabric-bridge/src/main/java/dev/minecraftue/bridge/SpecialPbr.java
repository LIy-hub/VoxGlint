package dev.minecraftue.bridge;

import net.minecraft.server.packs.resources.ResourceManager;

import java.io.DataInputStream;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.charset.StandardCharsets;
import java.security.DigestInputStream;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Map;

/** Native-sized and animated entries stay out of the static 64px promotion pass. */
final class SpecialPbr {
    private static final Map<String, Entry> ENTRIES;
    private static final byte[] REVISION;

    record Entry(int width, int height, byte[] source, byte[] metadata, int[] sequence,
                 VanillaPbr.Material[] frames) {
        boolean animated() { return metadata != null; }
        boolean changing() { return frames.length > 1; }
        VanillaPbr.Material first(TerrainAtlas.Sprite sprite) {
            return frames[changing() ? sprite.frameY() / 16 : 0];
        }
    }

    static {
        var entries = new HashMap<String, Entry>();
        var revision = VanillaPbr.sha256();
        int physical = 0;
        try {
            for (var file : new String[]{"native-special-wood.dyn", "native-special-ghast.dyn",
                    "native-special-final.dyn", "animated-candidate.vgf", "animated-more-candidate.vgf",
                    "animated-final-candidate.vgf"}) {
                try (var in = new DataInputStream(new DigestInputStream(VanillaPbr.open(file), revision))) {
                    physical += read(in, file.endsWith(".vgf"), entries);
                }
            }
            if (entries.size() != 96 || physical != 305 ||
                    entries.values().stream().filter(Entry::animated).count() != 41)
                throw new IOException("Incomplete special PBR library");
        } catch (IOException e) {
            throw new UncheckedIOException(e);
        }
        ENTRIES = Map.copyOf(entries);
        REVISION = revision.digest();
    }

    private SpecialPbr() {}

    static java.util.Set<String> names() { return ENTRIES.keySet(); }

    static void updateKey(MessageDigest key) { key.update(REVISION); }

    static int read(DataInputStream in, boolean animation, Map<String, Entry> entries) throws IOException {
        if (in.readInt() != (animation ? 0x56474631 : 0x44594e31)) throw new IOException("Invalid VGF1/DYN1 magic");
        int count = in.readUnsignedShort(), total = 0;
        long remaining = 16L * 1024 * 1024;
        if (count < 1 || count > 96) throw new IOException("Invalid special PBR count");
        for (int i = 0; i < count; i++) {
            int n = in.readUnsignedByte();
            if (n == 0 || n > 127) throw new IOException("Invalid sprite name length");
            byte[] name = new byte[n];
            in.readFully(name);
            String id = new String(name, StandardCharsets.US_ASCII);
            if (!id.matches(animation ? "[a-z0-9_]+" : "(block|entity)/[a-z0-9_]+(/[a-z0-9_]+)*"))
                throw new IOException("Invalid special sprite ID");
            if (animation) id = "block/" + id;
            byte[] source = new byte[32], metadata = animation ? new byte[32] : null;
            in.readFully(source);
            if (animation) in.readFully(metadata);
            int width = in.readUnsignedShort(), height = in.readUnsignedShort();
            int a = in.readUnsignedShort(), b = in.readUnsignedShort();
            int[] sequence = null;
            boolean interpolate = false;
            int frames = 1;
            if (animation) {
                int flag = in.readUnsignedByte();
                if (width != 16 || a < 2 || a > 256 || height != 16 * a || b < 1 || b > 4096 || flag > 1)
                    throw new IOException("Invalid VGF1 geometry or sequence");
                interpolate = flag != 0;
                frames = a;
                total += frames;
                sequence = new int[b];
                for (int k = 0; k < b; k++) {
                    sequence[k] = in.readUnsignedShort();
                    if (sequence[k] >= frames || in.readUnsignedShort() == 0)
                        throw new IOException("Invalid VGF1 timeline");
                }
            } else if (width < 1 || height < 1 || width > 64 || height > 64 || a != width * 4 || b != height * 4) {
                throw new IOException("Invalid DYN1 geometry");
            }
            int w = width * 4, h = animation ? 64 : height * 4;
            remaining -= (long) frames * w * h * 6;
            if (remaining < 0) throw new IOException("Oversized auxiliary maps");
            var maps = new VanillaPbr.Material[frames];
            boolean changing = false;
            for (int frame = 0; frame < frames; frame++) {
                var pixels = new byte[w * h * 6];
                in.readFully(pixels);
                maps[frame] = new VanillaPbr.Material(source, pixels, w, h);
                if (frame > 0 && !Arrays.equals(maps[0].pixels(), pixels)) changing = true;
            }
            // Interpolated sequences in this release all use frame-invariant surface geometry.
            if (changing && interpolate) throw new IOException("Unsupported varying interpolated maps " + id);
            if (!changing && animation) maps = Arrays.copyOf(maps, 1);
            if (entries.putIfAbsent(id, new Entry(width, height, source, metadata, sequence, maps)) != null)
                throw new IOException("Duplicate special sprite " + id);
        }
        if (in.read() != -1) throw new IOException("Trailing special PBR bytes");
        return total;
    }

    // A different sheet or timing file can have exactly the same first frame.
    static void hashAdmission(MessageDigest key, TerrainAtlas.Sprite sprite, ResourceManager resources) {
        if (ENTRIES.containsKey(sprite.name().getPath()))
            key.update((byte) (match(sprite, resources) == null ? 0 : 1));
    }

    static Entry match(TerrainAtlas.Sprite sprite, ResourceManager resources) {
        var id = sprite.name();
        if (!id.getNamespace().equals("minecraft")) return null;
        var entry = ENTRIES.get(id.getPath());
        if (entry == null || sprite.width() != entry.width ||
                sprite.height() != (entry.animated() ? 16 : entry.height)) return null;
        var image = sprite.images()[0];
        if (image.getWidth() != entry.width || image.getHeight() != entry.height) return null;
        if (entry.animated()) {
            if (resources == null || sprite.frameY() != entry.sequence[0] * 16 || sprite.frameX() != 0) return null;
            for (var suffix : new String[]{"_n", "_s"})
                if (resources.getResource(TerrainMaterialAtlas.sidecarPath(id, suffix)).isPresent()) return null;
            var meta = resources.getResource(id.withPrefix("textures/").withSuffix(".png.mcmeta"));
            if (meta.isEmpty()) return null;
            try (var input = meta.get().open()) {
                var raw = input.readNBytes(65537);
                if (raw.length > 65536 || !Arrays.equals(VanillaPbr.sha256().digest(raw), entry.metadata)) return null;
            } catch (IOException e) {
                com.mojang.logging.LogUtils.getLogger().warn("Cannot verify animation metadata {}", id, e);
                return null;
            }
        }
        byte[] rgba = new byte[entry.width * entry.height * 4];
        for (int y = 0, k = 0; y < entry.height; y++) {
            for (int x = 0; x < entry.width; x++, k += 4) {
                int c = McAtlas.pixel(image, x, y);
                // Minecraft can dilate RGB into fully transparent texels while building mips.
                // Native and VGF1 fingerprints both use zero RGB there. Retain every alpha bit.
                if ((c >>> 24) == 0) continue;
                rgba[k] = (byte) (c >>> 16);
                rgba[k + 1] = (byte) (c >>> 8);
                rgba[k + 2] = (byte) c;
                rgba[k + 3] = (byte) (c >>> 24);
            }
        }
        return Arrays.equals(VanillaPbr.sha256().digest(rgba), entry.source) ? entry : null;
    }
}
