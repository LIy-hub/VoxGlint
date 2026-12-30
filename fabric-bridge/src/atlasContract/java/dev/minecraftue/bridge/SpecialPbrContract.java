package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.resources.MultiPackResourceManager;

import java.io.ByteArrayInputStream;
import java.io.DataInputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;

final class SpecialPbrContract {
    static void run(Path root) throws Exception {
        int heights = 0;
        try (var empty = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of())) {
            for (String id : VanillaPbr.names()) {
                try (var stream = resource(id, ""); var image = NativeImage.read(stream)) {
                    require(VanillaPbr.match(McResources.vanilla(id), image) != null, "static mismatch " + id);
                    if (image.getHeight() != 16) continue;
                    var sprite = new TerrainAtlas.Sprite(McResources.vanilla(id), new NativeImage[]{image},
                            0, 0, 16, 16, 0, 0, 0);
                    if (VanillaHeight.match(sprite, empty) != null) heights++;
                }
            }
        }
        require(heights == 41, "26.3 compatible POM height maps " + heights);
        require(VanillaPbr.names().size() == 1133, "static inventory");
        var pack = Files.createTempDirectory(Files.createDirectories(root), "meta");
        int count = 0, changing = 0, animated = 0, cutouts = 0;
        for (String id : SpecialPbr.names()) {
            require(!VanillaPbr.names().contains(id), "duplicate sprite " + id);
            try (var meta = resource(id, ".mcmeta")) {
                if (meta == null) continue;
                var path = pack.resolve("assets/minecraft/textures/" + id + ".png.mcmeta");
                Files.createDirectories(path.getParent());
                Files.copy(meta, path);
            }
        }
        try (var manager = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of(TestPacks.open("special", pack)))) {
            for (String id : SpecialPbr.names()) {
                try (var stream = resource(id, ""); var image = NativeImage.read(stream)) {
                    int w = image.getWidth(), h = image.getHeight();
                    boolean anim = Files.exists(pack.resolve("assets/minecraft/textures/" + id + ".png.mcmeta"));
                    var sprite = new TerrainAtlas.Sprite(McResources.vanilla(id), new NativeImage[]{image},
                            32, 32, w, anim ? 16 : h, 0, 0, 0);
                    var entry = SpecialPbr.match(sprite, manager);
                    require(entry != null, "special mismatch " + id);
                    count++;
                    if (entry.animated()) {
                        animated++;
                        boolean dilated = false;
                        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                            if ((McAtlas.pixel(image, x, y) >>> 24) == 0) {
                                TestTextures.pixel(image, x, y, 0x00442211);
                                dilated = true;
                            }
                        }
                        if (dilated) {
                            cutouts++;
                            require(SpecialPbr.match(sprite, manager) == entry, "transparent RGB mismatch " + id);
                        }
                    }
                    if (entry.changing()) {
                        changing++;
                        var clock = new AtomicInteger();
                        var patches = new AnimatedPbr();
                        var regions = AtlasPatchCodec.regions(32, 32, 16, 16, 0, 64, 64, 5, 5, 0);
                        patches.bind(sprite, regions, 0, clock::get, true, entry);
                        var initial = patches.snapshot(7, regions);
                        var base = ByteBuffer.allocate(1);
                        require(AnimatedPbr.group(base, initial, 0).size() == 1, "legacy capability");
                        require(AnimatedPbr.group(base, initial, 1L << 45).size() == 3, "coupled animation");
                        require(AnimatedPbr.group(base, initial, 1L << 40).size() == 1, "fluid topology cannot enable animation");
                        require(initial.get(0).getInt(9) == -2 && initial.get(1).getInt(9) == -1, "patch IDs");
                        boolean different = false;
                        for (int k = 1; k < entry.sequence().length; k++) {
                            clock.set(k);
                            if (!patches.snapshot(7, regions).equals(initial)) different = true;
                        }
                        require(different, "unchanging patch " + id);
                    }
                    try (var atlas = new TerrainMaterialAtlas(List.of(sprite), manager, 5, TerrainReliefSettings.DISABLED)) {
                        var normal = atlas.tile(BridgeWire.NORMAL_ATLAS_ROWS, 0);
                        require(normal.mips() != null && normal.mips()[0].capacity() >= w * sprite.height(), "bad projection " + id);
                    }
                    if (anim) {
                        var metadata = pack.resolve("assets/minecraft/textures/" + id + ".png.mcmeta");
                        byte[] bytes = Files.readAllBytes(metadata);
                        Files.writeString(metadata, " ", java.nio.file.StandardOpenOption.APPEND);
                        require(SpecialPbr.match(sprite, manager) == null, "changed metadata matched " + id);
                        Files.write(metadata, bytes);
                        require(SpecialPbr.match(sprite, manager) != null, "metadata restore " + id);
                    }
                    TestTextures.pixel(image, w - 1, h - 1, McAtlas.pixel(image, w - 1, h - 1) ^ 0xff000000);
                    require(SpecialPbr.match(sprite, manager) == null, "changed art matched " + id);
                }
            }
        }
        require(count == 96 && animated == 41 && changing == 8 && cutouts == 15, "special inventory");
        for (boolean animation : new boolean[]{false, true}) {
            try (var raw = VanillaPbr.open(animation ? "animated-candidate.vgf" : "native-special-final.dyn")) {
                byte[] file = raw.readAllBytes();
                reject(new byte[8], animation);
                reject(java.util.Arrays.copyOf(file, file.length - 1), animation);
                reject(java.util.Arrays.copyOf(file, file.length + 1), animation);
                int geometry = 7 + Byte.toUnsignedInt(file[6]) + (animation ? 64 : 32);
                file[geometry] = (byte) 0xff;
                reject(file, animation);
            }
        }
        System.out.println("PBR 26.3 verified 1133 static, 55 native, 41 animated 8 varying timelines and 41 POM maps");
    }

    private static void reject(byte[] raw, boolean animation) {
        try (var in = new DataInputStream(new ByteArrayInputStream(raw))) {
            SpecialPbr.read(in, animation, new HashMap<>());
            throw new AssertionError("Malformed special PBR file accepted");
        } catch (IOException expected) { /* rejected */ }
    }

    private static java.io.InputStream resource(String id, String suffix) {
        return SpecialPbrContract.class.getResourceAsStream("/assets/minecraft/textures/" + id + ".png" + suffix);
    }

    private static void require(boolean ok, String reason) {
        if (!ok) throw new AssertionError(reason);
    }
}
