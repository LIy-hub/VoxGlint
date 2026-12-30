package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.PathPackResources;
import net.minecraft.server.packs.resources.MultiPackResourceManager;

import javax.imageio.ImageIO;
import java.awt.image.BufferedImage;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.nio.file.StandardOpenOption;
import java.util.HashMap;
import java.util.List;

final class TerrainAtlasContract {
    private static final int ALBEDO = 0x91234065;
    private static final TerrainReliefSettings RELIEF = Boolean.getBoolean("minecraftue.gradientNormals")
            ? TerrainReliefSettings.DEFAULT : TerrainReliefSettings.DISABLED;

    public static void main(String[] args) throws Exception {
        check(BridgeWire.NORMAL_ATLAS_ROWS == 27 && BridgeWire.PBR_ATLAS_ROWS == 28, "terrain atlas packet types");
        check(LabPbr.decodeSpecular(0xff80e500, 71) == 0x473f0000, "roughness decode, dielectric and alpha 255");
        check(LabPbr.decodeSpecular(0xfe80e600, 71) == 0x473fffff, "first hardcoded metal and full emission");
        check(LabPbr.decodeSpecular(0x7fff_ff00, 255) == 0xff00ff80, "custom metal and half emission");
        check(LabPbr.decodeNormal(0x0080_ee00) == LabPbr.decodeNormal(0xff80_eeff), "normal ignores height/AO");
        check(((LabPbr.decodeNormal(0x0080_ee00) >>> 8) & 255) == 238, "LabPBR positive Y stays down");
        check((LabPbr.decodeNormal(0x00ff_ff00) & 255) == 128, "out-of-disk XY normalizes with Z=0");
        check(LabPbr.decodePorosity(0x0000_0040) == 255 && LabPbr.decodePorosity(0x0000_0020) == 128
                && LabPbr.decodePorosity(0x0000_0041) == 0, "LabPBR porosity decode and SSS exclusion");
        testSidecarBoxFilter(Path.of(args[0]).resolve("sidecar-box"));
        testResourcePack(Path.of(args[0]));
        testWaterNormals(Path.of(args[0]).resolve("water-normals"));
        testPatternedEmission(Path.of(args[0]).resolve("patterned-emission"));
        testAuthoredMineralEmission(Path.of(args[0]).resolve("authored-mineral-emission"));
        testLampHardware(Path.of(args[0]).resolve("material-lights"));
        testReliefSettings(Path.of(args[0]).resolve("relief-settings.properties"));
        testGeneratedNormals(Path.of(args[0]).resolve("generated-normals"));
        testAtlasPatch();
        testAtlasSpriteBounds();
        testNetherMaterials();
        testVanillaPbr(Path.of(args[0]).resolve("vanilla-pbr"));
        if ("26.3".equals(System.getProperty("minecraftue.pbrContractTarget", "26.3")))
            SpecialPbrContract.run(Path.of(args[0]).resolve("special-pbr"));
        testExtendedAndOversizedAtlases(Path.of(args[0]).resolve("extended-oversized"));
        testQuirkyResourcePacks(Path.of(args[0]).resolve("quirky-packs"));
        testSidecarMipAlignment();
        testDynamicScaleAndWidePatches();
        System.out.println("Terrain atlas contract passed");
    }

    private static void testSidecarBoxFilter(Path folder) throws Exception {
        writeStripeSidecar(folder, "stone_s", 0xff00_e640, 0xfeff_2841);
        writeStripeSidecar(folder, "stone_n", 0xffff_8020, 0xff80_80e0);
        writeRect(folder, "andesite_s", 4097, 3, 0xfeff_e640);
        try (var image = new NativeImage(8, 8, false);
             var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of(pack(folder)))) {
            TestTextures.fill(image, 0, 0, 8, 8, 0xff80_8080);
            var stone = reliefSprite("stone", new NativeImage[]{image}, 0);
            var andesite = reliefSprite("andesite", new NativeImage[]{image}, 0);
            for (int shift : new int[]{0, 1}) {
                try (var materials = new TerrainMaterialAtlas(List.of(stone, andesite), resources, 1,
                        TerrainReliefSettings.DISABLED, shift)) {
                    int pbr = materials.tile(BridgeWire.PBR_ATLAS_ROWS, 0).sample(0, 0);
                    int normal = materials.tile(BridgeWire.NORMAL_ATLAS_ROWS, 0).sample(0, 0);
                    check((pbr & 255) == 128, "emission sentinel 255 plus full emission 254 averages to half power");
                    check(((pbr >>> 8) & 255) == 128, "coded metal plus dielectric F0 averages to half metallic");
                    check((normal >>> 24) == 128, "porosity 64 plus SSS 65 averages to half porosity");
                    check(((pbr >>> 16) & 255) == 128, "smooth and rough pixels average in linear roughness");
                    double nx = ((normal >>> 16) & 255) * (2.0 / 255) - 1.0;
                    double ny = ((normal >>> 8) & 255) * (2.0 / 255) - 1.0;
                    double nz = (normal & 255) * (2.0 / 255) - 1.0;
                    check(nx > 0.69 && nz > 0.69 && Math.abs(nx - nz) < 0.02
                                    && Math.abs(nx * nx + ny * ny + nz * nz - 1.0) < 0.02 && (pbr >>> 24) == 128,
                            "normal filtering reconstructs Z per texel, renormalizes the hemisphere sum and averages AO");
                    int oversized = materials.tile(BridgeWire.PBR_ATLAS_ROWS, 1).sample(0, 0);
                    check((oversized & 0xffffff) == 0x00ffff, "oversize odd-width sidecar keeps bounded decimation");
                }
            }
        }
        var odd = LabPbr.sampleBox((x, y) -> x == 1 ? 0xfeff_0000 : 0xffff_0000, 3, 1, 2, 1, 0, 0, false);
        check((odd.packed() & 255) == 85, "odd downscale weights a texel split across two destination pixels");
    }

    private static void writeStripeSidecar(Path pack, String id, int even, int odd) throws Exception {
        var image = new BufferedImage(16, 16, BufferedImage.TYPE_4BYTE_ABGR);
        for (int y = 0; y < image.getHeight(); y++) {
            for (int x = 0; x < image.getWidth(); x++) {
                image.setRGB(x, y, x % 2 == 0 ? even : odd);
            }
        }
        Path path = pack.resolve("assets/minecraft/textures/block/" + id + ".png");
        Files.createDirectories(path.getParent());
        check(ImageIO.write(image, "PNG", path.toFile()), "PNG writer available");
    }

    private static void testVanillaPbr(Path folder) throws Exception {
        String target = System.getProperty("minecraftue.pbrContractTarget", "26.3");
        // Expected exceptions are pinned from SHA-1 verified official client assets.
        // For every other entry the expected result is a matching baked mask.
        List<String> missing = switch (target) {
            case "26.2" -> List.of(
                    "poplar_planks", "poplar_log", "poplar_log_top", "stripped_poplar_log", "stripped_poplar_log_top",
                    "poplar_door_bottom");
            case "26.3" -> List.of();
            case "26.4.1" -> List.of();
            case "1.20.1" -> List.of(
                    "pale_oak_planks", "pale_oak_log", "pale_oak_log_top", "stripped_pale_oak_log",
                    "stripped_pale_oak_log_top", "poplar_planks", "poplar_log", "poplar_log_top", "stripped_poplar_log",
                    "stripped_poplar_log_top", "polished_tuff", "tuff_bricks", "quartz_pillar_side",
                    "purpur_pillar_side", "chiseled_copper", "exposed_chiseled_copper", "weathered_chiseled_copper",
                    "oxidized_chiseled_copper", "chiseled_tuff", "chiseled_tuff_top", "chiseled_tuff_bricks",
                    "chiseled_tuff_bricks_top", "chiseled_cinnabar", "chiseled_sulfur", "chiseled_resin_bricks",
                    "cinnabar_bricks", "sulfur_bricks", "resin_bricks", "cinnabar", "sulfur", "polished_cinnabar",
                    "polished_sulfur", "resin_block", "copper_door_bottom", "exposed_copper_door_bottom",
                    "weathered_copper_door_bottom", "oxidized_copper_door_bottom", "white_bed_foot_up",
                    "white_bed_head_up", "orange_bed_foot_up", "orange_bed_head_up", "magenta_bed_foot_up",
                    "magenta_bed_head_up", "light_blue_bed_foot_up", "light_blue_bed_head_up", "yellow_bed_foot_up",
                    "yellow_bed_head_up", "lime_bed_foot_up", "lime_bed_head_up", "pink_bed_foot_up",
                    "pink_bed_head_up", "gray_bed_foot_up", "gray_bed_head_up", "light_gray_bed_foot_up",
                    "light_gray_bed_head_up", "cyan_bed_foot_up", "cyan_bed_head_up", "purple_bed_foot_up",
                    "purple_bed_head_up", "blue_bed_foot_up", "blue_bed_head_up", "brown_bed_foot_up",
                    "brown_bed_head_up", "green_bed_foot_up", "green_bed_head_up", "red_bed_foot_up", "red_bed_head_up",
                    "black_bed_foot_up", "black_bed_head_up", "pale_moss_block", "pale_oak_door_bottom",
                    "pale_oak_door_top", "pale_oak_trapdoor", "poplar_door_bottom", "crafter_bottom", "crafter_east",
                    "crafter_north", "crafter_south", "crafter_top", "crafter_west", "bed_down");
            case "1.21.1" -> List.of(
                    "pale_oak_planks", "pale_oak_log", "pale_oak_log_top", "stripped_pale_oak_log",
                    "stripped_pale_oak_log_top", "poplar_planks", "poplar_log", "poplar_log_top", "stripped_poplar_log",
                    "stripped_poplar_log_top", "quartz_pillar_side", "purpur_pillar_side", "chiseled_cinnabar",
                    "chiseled_sulfur", "chiseled_resin_bricks", "cinnabar_bricks", "sulfur_bricks", "resin_bricks",
                    "cinnabar", "sulfur", "polished_cinnabar", "polished_sulfur", "resin_block", "white_bed_foot_up",
                    "white_bed_head_up", "orange_bed_foot_up", "orange_bed_head_up", "magenta_bed_foot_up",
                    "magenta_bed_head_up", "light_blue_bed_foot_up", "light_blue_bed_head_up", "yellow_bed_foot_up",
                    "yellow_bed_head_up", "lime_bed_foot_up", "lime_bed_head_up", "pink_bed_foot_up",
                    "pink_bed_head_up", "gray_bed_foot_up", "gray_bed_head_up", "light_gray_bed_foot_up",
                    "light_gray_bed_head_up", "cyan_bed_foot_up", "cyan_bed_head_up", "purple_bed_foot_up",
                    "purple_bed_head_up", "blue_bed_foot_up", "blue_bed_head_up", "brown_bed_foot_up",
                    "brown_bed_head_up", "green_bed_foot_up", "green_bed_head_up", "red_bed_foot_up", "red_bed_head_up",
                    "black_bed_foot_up", "black_bed_head_up", "pale_moss_block", "pale_oak_door_bottom",
                    "pale_oak_door_top", "pale_oak_trapdoor", "poplar_door_bottom", "bed_down");
            default -> throw new IllegalArgumentException("Unknown PBR contract target " + target);
        };
        List<String> mismatched = switch (target) {
            case "26.2" -> List.of(
                    "hay_block_side");
            case "26.3" -> List.of();
            case "26.4.1" -> List.of(
                    "jukebox_side", "jukebox_top");
            case "1.20.1" -> List.of(
                    "stripped_spruce_log_top", "nether_bricks", "cracked_nether_bricks", "red_nether_bricks",
                    "chiseled_nether_bricks", "hay_block_side");
            case "1.21.1" -> List.of(
                    "stripped_spruce_log_top", "nether_bricks", "cracked_nether_bricks", "red_nether_bricks",
                    "chiseled_nether_bricks", "hay_block_side");
            default -> throw new IllegalArgumentException("Unknown PBR contract target " + target);
        };
        int tested = 0, absent = 0, fallback = 0;
        int n = BridgeWire.NORMAL_ATLAS_ROWS, p = BridgeWire.PBR_ATLAS_ROWS;
        try (var empty = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of())) {
            for (String name : MaterialGallery.NAMES) {
                var id = McResources.vanilla("block/" + name);
                try (var input = TerrainAtlasContract.class.getResourceAsStream("/assets/minecraft/textures/block/" + name + ".png")) {
                    if (missing.contains(name)) {
                        check(input == null, "Expected absent vanilla texture changed " + target + ": " + name);
                        absent++;
                        continue;
                    }
                    check(input != null, "Unexpected absent vanilla texture " + target + ": " + name);
                    try (var image = NativeImage.read(input)) {
                        if (mismatched.contains(name)) {
                            check(VanillaPbr.match(id, image) == null, "Mismatched mask must not apply " + target + ": " + name);
                            fallback++;
                            continue;
                        }
                        check(VanillaPbr.match(id, image) != null, "missing built-in " + name);
                        tested++;
                        if (name.equals("magma")) {
                            TestTextures.pixel(image, 0, 16, 0);
                            check(VanillaPbr.match(id, image) == null, "second frame mismatch");
                            continue;
                        }
                        try (var expanded = VanillaPbr.expand(image)) {
                            var sprite = new TerrainAtlas.Sprite(id, new NativeImage[]{expanded}, 0, 0, 64, 64, 0, 0, 0);
                            check(VanillaPbr.match(sprite) != null, "expanded " + name);
                            try (var maps = new TerrainMaterialAtlas(List.of(sprite), empty, 5, RELIEF)) {
                                var normal = maps.tile(n, 0);
                                var packed = maps.tile(p, 0);
                                boolean slopes = false, roughness = false;
                                for (int i = 1; i < 4096; i++) {
                                    slopes |= (normal.sample(0, i) & 0xffffff) != (normal.sample(0, 0) & 0xffffff);
                                    roughness |= ((packed.sample(0, i) ^ packed.sample(0, 0)) & 0xff0000) != 0;
                                }
                                check(slopes && roughness, "varying normal and roughness " + name);
                                check((normal.sample(4, 0) & 255) > 128, "normalized mip " + name);
                            }
                            TestTextures.pixel(expanded, 1, 1, 0xffff00ff);
                            check(VanillaPbr.match(sprite) == null, "custom subpixel " + name);
                        }
                        TestTextures.pixel(image, 0, 0, 0xffff00ff);
                        check(VanillaPbr.match(id, image) == null, "same-size resource pack " + name);
                    }
                }
            }
        }
        check(absent == missing.size() && fallback == mismatched.size()
                && tested + absent + fallback == MaterialGallery.NAMES.length, "PBR coverage accounting " + target);
        System.out.println("Built-in PBR match " + target + ": " + tested + ", absent " + absent + ", fingerprint fallback " + fallback);
        var stoneId = McResources.vanilla("block/stone");
        var base = new TestSidecar(stoneId, new FrameSize(16, 16), vanillaAlbedo("stone"));
        var stitched = TerrainMipAlignment.align(List.of(base), 4);
        try (var replacement = stitched.get(0)) {
            check(base.closes == 1 && replacement.width() == 64, "static PBR tile at stitch");
        }
        for (boolean normalOnly : new boolean[]{true, false}) {
            Path root = folder.resolve(normalOnly ? "normal" : "specular");
            writeRect(root, normalOnly ? "stone_n" : "stone_s", 16, 16, 0xff80ee40);
            try (var packs = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of(pack(root)));
                 var image = vanillaAlbedo("stone")) {
                var sprite = new TerrainAtlas.Sprite(stoneId, new NativeImage[]{image}, 0, 0, 16, 16, 0, 0, 0);
                try (var maps = new TerrainMaterialAtlas(List.of(sprite), packs, 1, RELIEF);
                     var ref = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of());
                     var builtin = new TerrainMaterialAtlas(List.of(sprite), ref, 1, RELIEF)) {
                    int normal = maps.tile(n, 0).sample(0, 0), packed = maps.tile(p, 0).sample(0, 0);
                    int expectedN = builtin.tile(n, 0).sample(0, 0), expectedP = builtin.tile(p, 0).sample(0, 0);
                    if (normalOnly) {
                        check(normal == LabPbr.decodeNormal(0xff80ee40, expectedN >>> 24)
                                && packed == LabPbr.withOcclusion(expectedP, 64), "normal pack owns AO");
                    } else {
                        check(packed == LabPbr.decodeSpecular(0xff80ee40, expectedP >>> 24)
                                && normal == LabPbr.withPorosity(expectedN, 255), "specular pack owns porosity");
                    }
                }
            }
        }
    }

    private static void testNetherMaterials() {
        check(TerrainMaterialAtlas.MATERIAL_REVISION == 18, "Vanilla PBR invalidates old atlas cache keys");
        var materials = TerrainMaterials.load();
        checkMaterial(materials, "block/sculk_vein", 0.74, 0.0, 0.0, 0.25);
        checkMaterial(materials, "block/short_grass", 0.98, 0.0, 0.0, 0.65);
        checkMaterial(materials, "block/poppy", 0.98, 0.0, 0.0, 0.65);
        checkMaterial(materials, "block/shroomlight", 0.38, 0.0, 1.0, 0.0);
        checkMaterial(materials, "block/nether_portal", 0.38, 0.0, 1.0, 0.0);
        checkMaterial(materials, "block/respawn_anchor_top", 0.14, 0.0, 0.90, 0.0);
        checkMaterial(materials, "block/respawn_anchor_side1", 0.14, 0.0, 0.90, 0.0);
        checkMaterial(materials, "block/respawn_anchor_side4", 0.14, 0.0, 0.90, 0.0);
        checkMaterial(materials, "block/crying_obsidian", 0.14, 0.0, 0.32, 0.0);
        checkMaterial(materials, "block/obsidian", 0.08, 0.0, 0.0, 0.0);
        checkMaterial(materials, "block/respawn_anchor_bottom", 0.12, 0.0, 0.0, 0.0);
        checkMaterial(materials, "block/respawn_anchor_side0", 0.12, 0.0, 0.0, 0.0);
        checkMaterial(materials, "block/respawn_anchor_top_off", 0.12, 0.0, 0.0, 0.0);
        checkMaterial(materials, "block/ancient_debris_side", 0.38, 0.45, 0.0, 0.10);
        checkMaterial(materials, "block/ancient_debris_top", 0.38, 0.45, 0.0, 0.10);
        checkMaterial(materials, "block/gilded_blackstone", 0.40, 0.25, 0.0, 0.15);
        checkMaterial(materials, "block/polished_blackstone", 0.32, 0.0, 0.0, 0.12);
        checkMaterial(materials, "block/polished_blackstone_bricks", 0.32, 0.0, 0.0, 0.12);
        checkMaterial(materials, "block/chiseled_polished_blackstone", 0.32, 0.0, 0.0, 0.12);
        checkMaterial(materials, "block/polished_basalt_side", 0.32, 0.0, 0.0, 0.12);
        checkMaterial(materials, "block/smooth_basalt", 0.32, 0.0, 0.0, 0.12);
        checkMaterial(materials, "block/glass", 0.008, 0.0, 0.0, 0.0);
        checkMaterial(materials, "block/lime_stained_glass", 0.008, 0.0, 0.0, 0.0);
        checkMaterial(materials, "block/yellow_stained_glass_pane_top", 0.008, 0.0, 0.0, 0.0);
        checkMaterial(materials, "block/blackstone", 0.48, 0.0, 0.0, 0.22);
        checkMaterial(materials, "block/basalt_side", 0.48, 0.0, 0.0, 0.22);
        checkMaterial(materials, "block/nether_bricks", 0.48, 0.0, 0.0, 0.22);
        checkMaterial(materials, "block/red_nether_bricks", 0.48, 0.0, 0.0, 0.22);
        checkMaterial(materials, "block/chiseled_nether_bricks", 0.48, 0.0, 0.0, 0.22);
        checkMaterial(materials, "block/cracked_nether_bricks", 0.48, 0.0, 0.0, 0.22);
        checkMaterial(materials, "block/cracked_polished_blackstone_bricks", 0.48, 0.0, 0.0, 0.22);
        checkMaterial(materials, "block/nether_wart_block", 0.56, 0.0, 0.0, 0.42);
        checkMaterial(materials, "block/warped_wart_block", 0.56, 0.0, 0.0, 0.42);
        checkMaterial(materials, "block/crimson_nylium", 0.56, 0.0, 0.0, 0.42);
        checkMaterial(materials, "block/warped_nylium_side", 0.56, 0.0, 0.0, 0.42);
        checkMaterial(materials, "block/crimson_stem", 0.56, 0.0, 0.0, 0.42);
        checkMaterial(materials, "block/crimson_stem_top", 0.56, 0.0, 0.0, 0.42);
        checkMaterial(materials, "block/warped_stem", 0.56, 0.0, 0.0, 0.42);
        checkMaterial(materials, "block/stripped_crimson_stem", 0.56, 0.0, 0.0, 0.42);
        checkMaterial(materials, "block/stripped_warped_stem_top", 0.56, 0.0, 0.0, 0.42);
        checkMaterial(materials, "block/netherrack", 0.92, 0.0, 0.0, 0.85);
        checkMaterial(materials, "block/soul_sand", 0.92, 0.0, 0.0, 0.85);
        checkMaterial(materials, "block/soul_soil", 0.92, 0.0, 0.0, 0.85);
        checkMaterial(materials, "block/bone_block_side", 0.92, 0.0, 0.0, 0.85);
        // Ensure overworld wildcard rules remain intact.
        checkMaterial(materials, "block/stone_bricks", 0.83, 0.0, 0.0, 0.65);
        checkMaterial(materials, "block/polished_andesite", 0.40, 0.0, 0.0, 0.25);
    }

    private static void checkMaterial(TerrainMaterials materials, String path,
                                      double roughness, double metallic, double emissive, double porosity) {
        var id = McResources.vanilla(path);
        int expectedPbr = LabPbr.packed((int) Math.round(roughness * 255.0), (int) Math.round(metallic * 255.0),
                (int) Math.round(emissive * 255.0), 255);
        int expectedPorosity = (int) Math.round(porosity * 255.0);
        int actualPbr = materials.forSprite(id);
        int actualPorosity = materials.porosityForSprite(id);
        check(actualPbr == expectedPbr && actualPorosity == expectedPorosity,
                path + " expected pbr=0x" + Integer.toHexString(expectedPbr) + " porosity=" + expectedPorosity
                        + " actual pbr=0x" + Integer.toHexString(actualPbr) + " porosity=" + actualPorosity);
    }

    private static void testPatternedEmission(Path folder) throws Exception {
        try (var magma = vanillaAlbedo("magma");
             var obsidian = vanillaAlbedo("crying_obsidian");
             var custom = new NativeImage(4, 4, false);
             var empty = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of())) {
            var magmaSprite = new TerrainAtlas.Sprite(McResources.vanilla("block/magma"),
                    new NativeImage[] {magma}, 0, 0, 16, 16, 0, 0, 0, new int[] {0, 1, 2});
            var obsidianSprite = new TerrainAtlas.Sprite(McResources.vanilla("block/crying_obsidian"),
                    new NativeImage[] {obsidian}, 16, 0, 16, 16, 0, 0, 0);
            var sprites = List.of(magmaSprite, obsidianSprite);
            var layout = new TerrainAtlasCache.Layout(64, 32, 1);
            try (var materials = new TerrainMaterialAtlas(sprites, empty, 1, RELIEF)) {
                check(countEmissive(materials.tile(BridgeWire.PBR_ATLAS_ROWS, 0), 256) == 96,
                        "magma cracks occupy the same 96 pixels across the actual animation");
                check(countEmissive(materials.tile(BridgeWire.PBR_ATLAS_ROWS, 1), 256) == 65,
                        "crying obsidian emits from the saturated purple veins");
            }

            byte[] key = TerrainAtlasCache.fingerprint(layout, sprites, empty, RELIEF);
            TestTextures.pixel(magma, 0, 16, McAtlas.pixel(magma, 0, 16) ^ 0x00000001);
            check(!Arrays.equals(key, TerrainAtlasCache.fingerprint(layout, sprites, empty, RELIEF)),
                    "magma changes outside the initial frame invalidate the static mask cache");

            Path cache = Files.createDirectories(folder.resolve("cache"));
            try (var cold = TerrainAtlasCache.prepare(cache, layout, sprites, empty, RELIEF);
                 var warm = TerrainAtlasCache.prepare(cache, layout, sprites, empty, RELIEF)) {
                var purple = cold.emissionColors.get(obsidianSprite.name());
                var orange = cold.emissionColors.get(magmaSprite.name());
                check(cold.shared && cold.emissionColors.equals(warm.emissionColors), "cold/warm emissive colors match");
                check(purple.blue() > purple.red() * 3.0 && purple.red() > purple.green() * 5.0,
                        "purple veins set the light hue");
                check(orange.red() > orange.green() * 3.0 && orange.green() > orange.blue() * 5.0,
                        "orange cracks set the light hue");
                System.out.printf("Vanilla emitter RGB: crying obsidian #%06X, magma #%06X%n",
                        TerrainEmission.toRgb(purple.red(), purple.green(), purple.blue(), 0),
                        TerrainEmission.toRgb(orange.red(), orange.green(), orange.blue(), 0));
            }

            Path overrides = folder.resolve("overrides");
            write(overrides, "crying_obsidian_s", 16, 0xff00_0000, 0xff00_0000);
            write(overrides, "example", "lamp_s", 4, 0xff00_0000, 0xfe00_0000);
            TestTextures.fill(custom, 0, 0, 4, 4, 0xffff_1100);
            TestTextures.fill(custom, 2, 2, 2, 2, 0xff00_66ff);
            var customSprite = new TerrainAtlas.Sprite(McResources.id("example", "block/lamp"),
                    new NativeImage[] {custom}, 32, 0, 4, 4, 0, 0, 0);
            try (var packs = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of(pack(overrides)));
                 var prepared = TerrainAtlasCache.prepare(cache, layout, List.of(obsidianSprite, customSprite), packs, RELIEF)) {
                check(prepared.emissionColors.get(obsidianSprite.name()).blue() == 0,
                        "authored zero emission wins over the crying obsidian mask");
                var blue = prepared.emissionColors.get(customSprite.name());
                check(TerrainEmission.toRgb(blue.red(), blue.green(), blue.blue(), 0) == 0x0066ff,
                        "modded light samples only the declared emissive pixels");
            }
        }
    }

    private static void testAuthoredMineralEmission(Path folder) throws Exception {
        write(folder,"sea_lantern_s",16,0xff00_0000,0xff00_0000);
        write(folder,"example","diamond_ore_s",16,0xff00_0000,0xff00_0000);
        try (var sea=vanillaAlbedo("sea_lantern"); var ore=vanillaAlbedo("diamond_ore");
             var packs=new MultiPackResourceManager(PackType.CLIENT_RESOURCES,List.of(pack(folder)))) {
            var seaId=McResources.vanilla("block/sea_lantern");
            var oreId=McResources.id("example","block/diamond_ore");
            var sprites=List.of(new TerrainAtlas.Sprite(seaId,new NativeImage[]{sea},0,0,16,16,0,0,0,new int[]{0,1,2,3,4}),
                    new TerrainAtlas.Sprite(oreId,new NativeImage[]{ore},16,0,16,16,0,0,0));
            try (var atlas=TerrainAtlasCache.prepare(null,new TerrainAtlasCache.Layout(32,16,1),sprites,packs,RELIEF)) {
                for (var sprite : sprites) {
                    var color=atlas.emissionColors.get(sprite.name());
                    check(color.authored() && !color.ore() && color.mode()==TextureEmission.PACKED && !color.tile().hasEmission(),
                            "an authored dark mask overrides the luminous body and the inferred mineral grains");
                }
            }
        }
    }

    private static NativeImage vanillaAlbedo(String texture) throws Exception {
        try (var input = TerrainAtlasContract.class.getResourceAsStream("/assets/minecraft/textures/block/" + texture + ".png")) {
            check(input != null, "vanilla texture " + texture);
            return NativeImage.read(input);
        }
    }

    private static void testLampHardware(Path folder) throws Exception {
        Files.createDirectories(folder);
        for (String name : TestTextures.lamps()) {
            try (var image = vanillaAlbedo(name);
                 var packs = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of())) {
                int[] frames = java.util.stream.IntStream.range(0, image.getHeight() / 16).toArray();
                var sprite = new TerrainAtlas.Sprite(McResources.vanilla("block/" + name),
                        new NativeImage[]{image}, 0, 0, 16, 16, 0, 0, 0, frames);
                try (var maps = new TerrainMaterialAtlas(List.of(sprite), packs, 1, RELIEF)) {
                    var tile = maps.tile(BridgeWire.PBR_ATLAS_ROWS, 0);
                    var mask = new BufferedImage(16, 16, BufferedImage.TYPE_INT_ARGB);
                    int active = 0;
                    for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
                        int e = tile.sample(0, y * 16 + x) & 255;
                        mask.setRGB(x, y, 0xff000000 | e * 0x010101);
                        if (e > 0) active++;
                        if (name.contains("lantern")) {
                            check((e != 0) == (x >= 1 && x <= 4 && y >= 3 && y <= 7), name + " window / metal");
                        } else if (name.contains("torch")) {
                            check(y < 9 || e == 0, name + " shaft stays dark");
                            check((tile.sample(0, 7 * 16 + 7) & 255) != 0, name + " head is emissive");
                        }
                    }
                    int expected = name.equals("magma") ? 96 : name.contains("lantern") ? 20 : name.equals("redstone_torch") ? 16 : 4;
                    check(active == expected, name + " texel coverage");
                    ImageIO.write(mask, "PNG", folder.resolve(name + "-mask.png").toFile());
                }
            }
        }
    }

    private static int countEmissive(TerrainMaterialAtlas.Tile tile, int pixels) {
        int count = 0;
        for (int i = 0; i < pixels; i++) {
            if ((tile.sample(0, i) & 255) != 0) {
                count++;
            }
        }
        return count;
    }

    private static void testReliefSettings(Path path) throws Exception {
        Files.writeString(path, "hudMaxFps=90\ndebugPanel=on\ngradientNormals=on\n");
        var legacy = BridgeSettings.read(path);
        check(legacy.debugPanel() == BridgeSettings.Toggle.ON
                        && legacy.effectiveRelief().equals(TerrainReliefSettings.DEFAULT),
                "legacy settings keep their controls and use the current relief defaults");
        var customized = new BridgeSettings(legacy.debugPanel(), BridgeSettings.Toggle.OFF,
                new TerrainReliefSettings(160, 8, 18));
        customized.save(path);
        var saved = BridgeSettings.read(path);
        check(saved.equals(customized) && saved.effectiveRelief().equals(TerrainReliefSettings.DISABLED),
                "disabled relief retains the instance's slider settings");
        Files.writeString(path, "gradientNormals=on\nreliefStrengthPercent=55\nreliefThresholdTenthsPercent=invalid\n"
                + "reliefMaxTiltDegrees=90\n");
        check(BridgeSettings.read(path).effectiveRelief().equals(TerrainReliefSettings.DEFAULT.withStrength(55)),
                "invalid relief fields revert individually to the defaults");
    }

    private static void testGeneratedNormals(Path folder) throws Exception {
        int authored = 0xff80_ae40;
        write(folder, "stone_bricks_n", 8, authored, authored);
        try (var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of(pack(folder)));
             var sheet = new NativeImage(32, 8, false);
             var mip = new NativeImage(16, 4, true)) {
            TestTextures.fill(sheet, 0, 0, 32, 8, 0xff30_3030);
            TestTextures.fill(sheet, 4, 0, 4, 8, 0xff60_6060);
            TestTextures.fill(sheet, 12, 0, 4, 8, 0xff34_3434);
            TestTextures.fill(sheet, 28, 0, 4, 8, 0xff60_6060);
            TestTextures.pixel(sheet, 24, 0, 0);
            for (int y = 0; y < 8; y++) {
                for (int x = 0; x < 8; x++) {
                    TestTextures.pixel(sheet, 16 + x, y, x + y >= 7 ? 0xffff_ffff : 0xff00_0000);
                }
            }
            var images = new NativeImage[] {sheet, mip};
            var cobble = reliefSprite("cobblestone", images, 0);
            var animated = new TerrainAtlas.Sprite(cobble.name(), images, 0, 0, 8, 8, 0, 0, 0, new int[] {0, 1});
            var sprites = List.of(cobble, reliefSprite("oak_planks", images, 0), reliefSprite("stone", images, 0),
                    reliefSprite("grass_block_top", images, 0), reliefSprite("oak_leaves", images, 0),
                    reliefSprite("bricks", images, 1), reliefSprite("bricks", images, 2),
                    reliefSprite("bricks", images, 3), animated, reliefSprite("stone_bricks", images, 0));
            var layout = new TerrainAtlasCache.Layout(8, 8, 2);
            check(!Arrays.equals(TerrainAtlasCache.fingerprint(layout, List.of(cobble), resources, RELIEF),
                    TerrainAtlasCache.fingerprint(layout, List.of(animated), resources, RELIEF)),
                    "changing a static texture to an animation invalidates cached relief");
            try (var materials = new TerrainMaterialAtlas(sprites, resources, 2, RELIEF)) {
                int normals = BridgeWire.NORMAL_ATLAS_ROWS;
                int rgb = 0x00ff_ffff;
                int flat = LabPbr.FLAT_NORMAL & rgb;
                int edge = 3 * 8 + 3;
                var cobbleNormals = materials.tile(normals, 0);
                int generated = cobbleNormals.sample(0, edge);
                if (RELIEF.strengthPercent() > 0) {
                    int wood = materials.tile(normals, 1).sample(0, edge);
                    int stone = materials.tile(normals, 2).sample(0, edge);
                    int cobbleX = (generated >>> 16) & 255;
                    int woodX = (wood >>> 16) & 255;
                    int stoneX = (stone >>> 16) & 255;
                    check(cobbleX < woodX && woodX < stoneX && stoneX < 128 && ((generated >>> 8) & 255) == 128,
                            "vertical seams tilt in the texture X direction with material-specific strength");
                    int mipX = (cobbleNormals.sample(1, 1 * 4 + 1) >>> 16) & 255;
                    check(cobbleX < mipX && mipX < 128, "normal mip averages relief at the seam");
                    int capped = materials.tile(normals, 6).sample(0, edge);
                    double diagonalSlope = -Math.tan(Math.toRadians(25.0)) / Math.sqrt(2.0);
                    check((capped & rgb) == (LabPbr.normal(diagonalSlope, diagonalSlope, 1.0) & rgb),
                            "strong diagonal contrast encodes the 25-degree tilt cap");
                    check((generated >>> 24) == TerrainMaterials.load().porosityForSprite(cobble.name()),
                            "generated normal preserves material porosity");
                } else {
                    check((generated & rgb) == flat, "disabled generation keeps opaque block normals flat");
                }
                check((cobbleNormals.sample(0, 3 * 8 + 7) & rgb) == flat,
                        "Sobel taps stay in the selected sprite frame");
                for (int index : new int[] {3, 4, 5, 7, 8}) {
                    check(materials.tile(normals, index).mips() == null,
                            sprites.get(index).name() + " in slot " + index + " stays flat without pixel storage");
                }
                check((materials.tile(normals, 9).sample(0, edge) & rgb) == (LabPbr.decodeNormal(authored) & rgb)
                                && (materials.tile(BridgeWire.PBR_ATLAS_ROWS, 9).sample(0, edge) >>> 24) == (authored & 255),
                        "authored normal and AO override generated relief");
            }
            testReliefControls(folder, sprites, resources, layout, authored);
        }
    }

    private static void testReliefControls(Path folder, List<TerrainAtlas.Sprite> sprites,
                                           MultiPackResourceManager resources, TerrainAtlasCache.Layout layout,
                                           int authored) throws Exception {
        var defaults = TerrainReliefSettings.DEFAULT;
        var lowRelief = new TerrainReliefSettings(50, 0, 12);
        int type = BridgeWire.NORMAL_ATLAS_ROWS;
        int rgb = 0x00ff_ffff;
        int edge = 3 * 8 + 3;
        try (var materials = new TerrainMaterialAtlas(sprites, resources, 2, lowRelief)) {
            double edgeSlope = -1.8 * 0.5 * 48.0 / 255.0;
            check((materials.tile(type, 0).sample(0, edge) & rgb) == (LabPbr.normal(edgeSlope, 0.0, 1.0) & rgb),
                    "strength slider scales the generated surface slope");
            check((materials.tile(type, 5).sample(0, edge) & rgb) != (LabPbr.FLAT_NORMAL & rgb),
                    "zero threshold keeps a color edge removed by the default threshold");
            double capped = -Math.tan(Math.toRadians(12.0)) / Math.sqrt(2.0);
            check((materials.tile(type, 6).sample(0, edge) & rgb) == (LabPbr.normal(capped, capped, 1.0) & rgb),
                    "tilt slider limits strong diagonal gradients");
            check((materials.tile(type, 9).sample(0, edge) & rgb) == (LabPbr.decodeNormal(authored) & rgb),
                    "relief sliders leave a resource pack's normal map intact");
        }

        var cobble = List.of(sprites.get(0));
        byte[] initial = TerrainAtlasCache.fingerprint(layout, cobble, resources, defaults);
        for (var changed : List.of(defaults.withStrength(50), defaults.withThreshold(0), defaults.withMaxTilt(12))) {
            check(!Arrays.equals(initial, TerrainAtlasCache.fingerprint(layout, cobble, resources, changed)),
                    "each relief setting contributes to cache identity");
        }
        Path cache = Files.createTempDirectory(folder, "relief-cache-");
        try (var before = TerrainAtlasCache.prepare(cache, layout, cobble, resources, defaults);
             var after = TerrainAtlasCache.prepare(cache, layout, cobble, resources, lowRelief);
             var warm = TerrainAtlasCache.prepare(cache, layout, cobble, resources, lowRelief)) {
            check(!Arrays.equals(before.checksum, after.checksum) && after.path.equals(warm.path)
                            && Arrays.equals(after.checksum, warm.checksum),
                    "rebaking with a changed profile publishes new atlas pixels and reuses its own cached result");
        }
    }

    private static TerrainAtlas.Sprite reliefSprite(String texture, NativeImage[] images, int frame) {
        return new TerrainAtlas.Sprite(McResources.vanilla("block/" + texture),
                images, 0, 0, 8, 8, 0, frame * 8, 0);
    }

    private static void testAtlasPatch() {
        var regions = List.of(new AtlasPatchStream.Region(0, 8, 6, 2, 1),
                new AtlasPatchStream.Region(1, 4, 3, 1, 1));
        int bytes = 3 * Integer.BYTES;
        var rgba = ByteBuffer.allocate(bytes).putInt(0x11223344).putInt(0x66778899).putInt(0xaabbccdd).flip();
        var frame = AtlasPatchStream.encode(67, BridgeWire.DYNAMIC_BLOCK_ATLAS, regions, bytes, rgba,
                AtlasPatchStream.plan(regions, bytes));
        check(frame.getInt() == frame.remaining() && Byte.toUnsignedInt(frame.get()) == 32, "atlas patch framing");
        check(frame.getInt() == 67 && frame.getInt() == 1 && frame.getShort() == 2, "atlas patch header");
        check(frame.getShort() == 0 && frame.getShort() == 8 && frame.getShort() == 6
                && frame.getShort() == 2 && frame.getShort() == 1, "atlas patch mip 0 region");
        check(frame.getInt() == 0x33221144 && frame.getInt() == 0x88776699, "atlas patch BGRA and alpha");
        check(frame.getShort() == 1 && frame.getShort() == 4 && frame.getShort() == 3
                && frame.getShort() == 1 && frame.getShort() == 1, "atlas patch mip 1 region");
        check(frame.getInt() == 0xccbbaadd && !frame.hasRemaining(), "atlas patch mip 1 pixels and size");

        // Two interleaved mips, a gap and a shifted/downsized source. The merged
        // rectangle starts above and to the left of the first requested pixel.
        var patches = List.of(new AtlasPatchStream.Region(0, 3, 1, 1, 2, 1, 0),
                new AtlasPatchStream.Region(0, 7, 3, 1, 1),
                new AtlasPatchStream.Region(1, 0, 0, 1, 1, 1, 1));
        var sources = patches.stream().map(r -> r.source(16, 16)).toList();
        var merged = AtlasPatchStream.plan(sources, 28);
        check(merged.copies().equals(List.of(new AtlasPatchStream.Region(1, 0, 0, 4, 3),
                new AtlasPatchStream.Region(0, 7, 3, 1, 1))) && merged.bytes() == 52, "coalesce by source mip");
        var pixels = ByteBuffer.allocate(merged.bytes() + 4).putInt(0);
        for (int i = 0; i < 13; ++i) pixels.putInt(i << 24 | 0x002233ff);
        pixels.flip().position(4);
        var result = AtlasPatchStream.encode(67, 1, patches, 16, pixels, merged);
        result.position(5 + BridgeWire.ATLAS_PATCH_HEADER_BYTES + BridgeWire.ATLAS_PATCH_REGION_BYTES);
        check(result.getInt() == 0x332207ff && result.getInt() == 0x33220bff, "merged row pitch and origin");
        result.position(result.position() + BridgeWire.ATLAS_PATCH_REGION_BYTES);
        check(result.getInt() == 0x33220cff, "next mip starts after complete copy");
        result.position(result.position() + BridgeWire.ATLAS_PATCH_REGION_BYTES);
        check(result.getInt() == 0x332203ff && !result.hasRemaining(), "downsampling skips gaps, no extra texels sent");
        var sprites = new ArrayList<AtlasPatchStream.Region>();
        for (int x = 0; x < 10; x++) {
            for (int mip = 0; mip < 5; mip++) {
                int edge = 16 >> mip;
                sprites.add(new AtlasPatchStream.Region(mip, x * edge, 0, edge, edge));
            }
        }
        int spriteBytes = sprites.stream().mapToInt(AtlasPatchStream.Region::pixelBytes).sum();
        var compact = AtlasPatchStream.plan(sprites, spriteBytes);
        check(compact.copies().size() == 5 && compact.bytes() == spriteBytes,
                "50 contiguous sprite regions require one read per mip without padding");
        var tiny = List.of(new AtlasPatchStream.Region(0, 0, 0, 1, 1),
                new AtlasPatchStream.Region(0, 100, 0, 1, 1));
        check(AtlasPatchStream.plan(tiny, 8).copies().size() == 2, "small updates constrain relative padding");
        var sparse = List.of(new AtlasPatchStream.Region(0, 0, 0, 1, 1),
                new AtlasPatchStream.Region(0, 16000, 16000, 1, 1));
        check(AtlasPatchStream.plan(sparse, 8).copies().size() == 2, "distant sparse reads remain separate");
        var full = List.of(new AtlasPatchStream.Region(0, 0, 0, 512, 1024),
                new AtlasPatchStream.Region(0, 513, 0, 512, 1024));
        check(AtlasPatchStream.plan(full, 4 << 20).copies().size() == 2, "respect global staging limit");
        List<AtlasPatchStream.Region> bands = new ArrayList<>();
        AtlasPatchStream.splitRegion(bands, 0, 246, 130, 1024, 513);
        int endRow = 130;
        for (var band : bands) {
            check(band.x() == 246 && band.y() == endRow && band.width() == 1024, "atlas patch split row layout");
            check(band.pixelBytes() + BridgeWire.ATLAS_PATCH_HEADER_BYTES + BridgeWire.ATLAS_PATCH_REGION_BYTES
                    <= BridgeWire.ATLAS_PACKET_BYTES, "atlas patch split budget");
            endRow += band.height();
        }
        check(bands.size() > 1 && endRow == 643, "atlas patch split coverage");
    }

    private static void testWaterNormals(Path folder) throws Exception {
        int sidecar = 0x0080_eeff;
        write(folder, "water_still_n", 16, sidecar, sidecar);
        write(folder, "water_flow_n", 32, sidecar, sidecar);
        try (var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of(pack(folder)));
             var sixteen = new NativeImage(16, 16, false);
             var thirtyTwo = new NativeImage(32, 32, false)) {
            var vanillaSize = new TerrainAtlas.Sprite(McResources.vanilla("block/water_still"),
                    new NativeImage[] {sixteen}, 0, 0, 16, 16, 0, 0, 0);
            var lowResNormal = new TerrainAtlas.Sprite(McResources.vanilla("block/water_still"),
                    new NativeImage[] {thirtyTwo}, 0, 0, 32, 32, 0, 0, 0);
            var highResNormal = new TerrainAtlas.Sprite(McResources.vanilla("block/water_flow"),
                    new NativeImage[] {thirtyTwo}, 0, 0, 32, 32, 0, 0, 0);
            try (var materials = new TerrainMaterialAtlas(List.of(vanillaSize, lowResNormal, highResNormal), resources, 1, RELIEF)) {
                int normal = BridgeWire.NORMAL_ATLAS_ROWS;
                int flat = LabPbr.FLAT_NORMAL & 0xffffff;
                check((materials.tile(normal, 0).sample(0, 0) & 0xffffff) == flat, "vanilla-size water stays flat");
                check((materials.tile(normal, 1).sample(0, 0) & 0xffffff) == flat, "low-res sidecar stays flat");
                check((materials.tile(normal, 2).sample(0, 0) & 0xffffff) == (LabPbr.decodeNormal(sidecar) & 0xffffff),
                        "high-res LabPBR water normal is preserved");
            }
        }
    }

    private static void testResourcePack(Path working) throws Exception {
        Path low = working.resolve("lower-priority");
        Path high = working.resolve("higher-priority");
        write(low, "stone_n", 4, 0xff80_80ff, 0x0080_ee40);
        write(low, "stone_s", 4, 0xff00_0000, 0xff00_0000);
        write(high, "stone_s", 8, 0xff00_0000, 0xfec0_e600);
        try (var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of(pack(low), pack(high)));
             var image = new NativeImage(4, 4, false);
             var mip = new NativeImage(2, 2, false)) {
            TestTextures.fill(image, 0, 0, 4, 4, 0x11224444);
            TestTextures.fill(image, 2, 2, 2, 2, ALBEDO);
            TestTextures.fill(mip, 0, 0, 2, 2, 0x66336688);
            TestTextures.pixel(mip, 1, 1, ALBEDO);
            var stone = new TerrainAtlas.Sprite(McResources.vanilla("block/stone"),
                    new NativeImage[] {image, mip}, 0, 0, 2, 2, 2, 2, 2);
            var iron = new TerrainAtlas.Sprite(McResources.vanilla("block/iron_block"),
                    new NativeImage[] {image, mip}, 8, 0, 2, 2, 2, 2, 2);
            var sprites = List.of(stone, iron);
            try (var materials = new TerrainMaterialAtlas(sprites, resources, 2, RELIEF)) {
                int normal = LabPbr.decodeNormal(0x0080_ee40, 0); // high-priority stone_s has B=0 -> porosity=0
                int ironNormal = LabPbr.withPorosity(LabPbr.FLAT_NORMAL, 0); // iron_block default porosity=0
                int pbr = 0x4010_ffff;
                int defaults = 0xff09_ff00;
                for (int level = 0; level < 2; level++) {
                    int width = 16 >> level;
                    int height = 8 >> level;
                    int slot = 6 >> level;
                    int ironStart = 8 >> level;
                    checkRows(BridgeWire.ATLAS_ROWS, level, width, height, sprites, materials,
                            (x, y) -> y < slot && (x < slot || x >= ironStart && x < ironStart + slot) ? ALBEDO : 0);
                    checkRows(BridgeWire.NORMAL_ATLAS_ROWS, level, width, height, sprites, materials,
                            (x, y) -> x < slot && y < slot ? normal : y < slot && x >= ironStart && x < ironStart + slot
                                    ? ironNormal : materials.fill(BridgeWire.NORMAL_ATLAS_ROWS));
                    checkRows(BridgeWire.PBR_ATLAS_ROWS, level, width, height, sprites, materials,
                            (x, y) -> x < slot && y < slot ? pbr : y < slot && x >= ironStart && x < ironStart + slot
                                    ? defaults : materials.fill(BridgeWire.PBR_ATLAS_ROWS));
                }
            }
            testDiskCache(working, high, resources, sprites);
        }
    }

    private static void testAtlasSpriteBounds() {
        check(BridgeWire.VERSION == 30 && BridgeWire.ATLAS_SPRITE_BOUNDS == 58
                        && ControlSharedMemory.CAP_ATLAS_SPRITE_BOUNDS == (1L << 33),
                "bounds are an optional v30 extension");
        var layout = new TerrainAtlasCache.Layout(8, 4, 2, 32, 16, 4, 2);
        var rects = List.of(
                new TerrainAtlas.SpriteBounds(5, 3, 16, 8),
                new TerrainAtlas.SpriteBounds(4, 0, 16, 8), // identical after downsampling
                new TerrainAtlas.SpriteBounds(17, 0, 19, 8), // vanishes at export resolution
                new TerrainAtlas.SpriteBounds(16, 8, 33, 17));
        var frame = TerrainAtlasTransfer.spriteBounds(0x81234567, layout, rects);
        check(frame.order() == ByteOrder.BIG_ENDIAN && frame.remaining() == 37 && frame.getInt() == 33
                        && frame.get() == 58 && frame.getInt() == 0x81234567 && frame.getShort() == 8
                        && frame.getShort() == 4 && frame.getShort() == 2 && frame.getShort() == 0 && frame.getInt() == 2,
                "sprite bounds use the final export dimensions and mip count");
        check(frame.getLong() == 0x0001_0000_0004_0002L && frame.getLong() == 0x0004_0002_0008_0004L
                        && !frame.hasRemaining(),
                "project exclusive edges, clip, skip empty rectangles and deduplicate at export resolution");
        check(TerrainAtlasTransfer.spriteBounds(1, layout, List.of(rects.get(2))) == null,
                "omit an empty table");

        var large = new TerrainAtlasCache.Layout(16384, 16, 1);
        var cells = new ArrayList<TerrainAtlas.SpriteBounds>();
        for (int i = 0; i < 131069; i++) {
            int x = i % 16384, y = i / 16384;
            cells.add(new TerrainAtlas.SpriteBounds(x, y, x + 1, y + 1));
        }
        cells.add(cells.get(0));
        var limit = TerrainAtlasTransfer.spriteBounds(2, large, cells);
        check(limit.getInt(17) == 131069 && limit.remaining() == 5 + 16 + 8 * 131069
                        && limit.getShort(21 + 16383 * 8 + 4) == 16384,
                "a full table fits a 1 MiB frame, including the exclusive 16K edge");
        cells.add(new TerrainAtlas.SpriteBounds(16383, 15, 16384, 16));
        check(TerrainAtlasTransfer.spriteBounds(2, large, cells) == null, "never send a truncated table");
    }

    private static void testAtlasTransfer(TerrainAtlasCache.Entry entry) throws Exception {
        long capability = ControlSharedMemory.CAP_ATLAS_SPRITE_BOUNDS;
        int scene = 9;
        var packets = new ArrayList<ByteBuffer>();
        try (var tx = new TerrainAtlasTransfer(entry, true)) {
            check(!tx.flush(scene, capability, 0, () -> false, packets::add) && packets.isEmpty(),
                    "queue pressure defers both bounds and pixels");
            check(!tx.flush(scene, capability, 0, () -> true, frame -> {
                packets.add(frame);
                return false;
            }) && packets.size() == 1 && packets.get(0).get(4) == BridgeWire.ATLAS_SPRITE_BOUNDS,
                    "failed bounds enqueue does not advance the transfer");
            check(!tx.flush(scene, capability, 0, () -> true, packets::add) && packets.size() == 3
                            && packets.get(1).equals(packets.get(0)) && packets.get(2).get(4) == BridgeWire.ATLAS_REFERENCE,
                    "retry the complete bounds before the cache offer");
            check(tx.flush(scene, capability, ((long) scene << 8) | BridgeWire.ATLAS_CACHE_READY, () -> true, packets::add)
                            && packets.size() == 4 && packets.get(3).get(4) == BridgeWire.ATLAS_USE,
                    "cache hit consumes the original bounds");
        }
        packets.clear();
        try (var tx = new TerrainAtlasTransfer(entry, true)) {
            check(!tx.flush(scene, ControlSharedMemory.CAP_WATER_BODIES, 0, () -> true, packets::add)
                            && packets.size() == 1 && packets.get(0).get(4) == BridgeWire.ATLAS_REFERENCE,
                    "older peers receive the original cache offer without bounds");
        }
        long experimental = capability | ControlSharedMemory.CAP_LAVA | ControlSharedMemory.CAP_VOXEL_LIGHTING;
        packets.clear();
        try (var tx = new TerrainAtlasTransfer(entry, true)) {
            check(!tx.flush(scene, experimental, 0, () -> true, packets::add)
                            && packets.size() == 1 && packets.get(0).get(4) == BridgeWire.ATLAS_REFERENCE,
                    "legacy lava flow bit must not solicit atlas bounds");
        }
        packets.clear();
        try (var tx = new TerrainAtlasTransfer(entry, true)) {
            check(!tx.flush(scene, experimental | ControlSharedMemory.CAP_LAVA_FLOW, 0, () -> true, packets::add)
                            && packets.size() == 2 && packets.get(0).get(4) == BridgeWire.ATLAS_SPRITE_BOUNDS
                            && packets.get(1).get(4) == BridgeWire.ATLAS_REFERENCE,
                    "negotiated lava flow and atlas bounds can be active together");
        }
    }

    private static void testAtlasRows(TerrainAtlasCache.Entry entry) throws Exception {
        var packets = new ArrayList<ByteBuffer>();
        try (var tx = new TerrainAtlasTransfer(entry, true)) {
            long deadline = System.nanoTime() + 5_000_000_000L;
            long reply = 0;
            while (!tx.flush(11, ControlSharedMemory.CAP_ATLAS_SPRITE_BOUNDS, reply, () -> true, packets::add)) {
                check(System.nanoTime() < deadline, "timed out waiting for atlas rows");
                reply = (11L << 8) | BridgeWire.ATLAS_CACHE_REJECTED;
                Thread.sleep(1);
            }
        }
        int firstRow = entry.shared ? 2 : 1;
        check(packets.get(0).get(4) == BridgeWire.ATLAS_SPRITE_BOUNDS && packets.get(0).getInt(5) == 11
                        && (!entry.shared || packets.get(1).get(4) == BridgeWire.ATLAS_REFERENCE)
                        && packets.get(firstRow).get(4) == BridgeWire.ATLAS_ROWS
                        && packets.stream().filter(f -> f.get(4) == BridgeWire.ATLAS_SPRITE_BOUNDS).count() == 1,
                "one bounds table before row transfer for shared=" + entry.shared);
    }

    private static void testExtendedAndOversizedAtlases(Path working) throws Exception {
        check(BridgeWire.MAX_ATLAS_EDGE == 16384 && BridgeWire.MAX_ATLAS_MIPS == 15,
                "extended atlas edge 16384 and 15 mips");
        check(BridgeWire.MAX_DYNAMIC_TEXTURES == 2048
                        && BridgeWire.MAX_DYNAMIC_TEXTURE_PIXELS == 64L * 1024 * 1024
                        && BridgeWire.MAX_DYNAMIC_SCENE_PIXELS == 256L * 1024 * 1024,
                "extended dynamic texture limits");
        check(ControlSharedMemory.CAP_EXTENDED_ATLAS == (1L << 22), "CAP_EXTENDED_ATLAS bit 22");

        var layout16k = TerrainAtlasCache.Layout.forSource(16384, 16384, 5, 16384, 15);
        check(layout16k.width() == 16384 && layout16k.height() == 16384
                        && layout16k.mips() == 5 && layout16k.scaleShift() == 0,
                "16384x16384 fits without downscaling under extended limits");
        check(layout16k.pixelBytes() > Integer.MAX_VALUE,
                "16384x16384 3-atlas byte size requires 64-bit offsets (" + layout16k.pixelBytes() + ")");

        var layout32x16 = TerrainAtlasCache.Layout.forSource(32768, 16384, 5, 16384, 15);
        check(layout32x16.width() == 16384 && layout32x16.height() == 8192
                        && layout32x16.mips() == 4 && layout32x16.scaleShift() == 1,
                "32768x16384 downscales with scaleShift=1");

        var layoutLegacy = TerrainAtlasCache.Layout.forSource(16384, 16384, 5,
                BridgeWire.LEGACY_MAX_ATLAS_EDGE, BridgeWire.LEGACY_MAX_ATLAS_MIPS);
        check(layoutLegacy.width() == 8192 && layoutLegacy.height() == 8192
                        && layoutLegacy.mips() == 4 && layoutLegacy.scaleShift() == 1,
                "16384x16384 downscales to 8192x8192 for legacy UE");

        var layoutSingleMip = TerrainAtlasCache.Layout.forSource(32768, 32768, 1, 16384, 15);
        check(layoutSingleMip.width() == 16384 && layoutSingleMip.height() == 16384
                        && layoutSingleMip.mips() == 1 && layoutSingleMip.scaleShift() == 1,
                "32768x32768 single-mip preserves mips=1 after downscaling");

        Path packDir = working.resolve("pack");
        writeRect(packDir, "stone_n", 16, 16, 0x0080_ee40);
        writeRect(packDir, "stone_s", 16, 16, 0xfec0_e600);
        try (var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of(pack(packDir)));
             var img16 = new NativeImage(4, 4, false);
             var img8 = new NativeImage(2, 2, false);
             var img4 = new NativeImage(1, 1, false)) {
            TestTextures.fill(img16, 0, 0, 4, 4, ALBEDO);
            TestTextures.fill(img8, 0, 0, 2, 2, ALBEDO);
            TestTextures.fill(img4, 0, 0, 1, 1, ALBEDO);
            var sprites = List.of(
                    new TerrainAtlas.Sprite(McResources.vanilla("block/stone"),
                            new NativeImage[] {img16, img8, img4}, 0, 0, 4, 4, 2, 0, 0),
                    new TerrainAtlas.Sprite(McResources.vanilla("block/iron_block"),
                            new NativeImage[] {img16, img8, img4}, 8, 0, 4, 4, 2, 0, 0)
            );
            Path cacheDir = Files.createDirectories(working.resolve("cache"));
            for (int sourceMips : new int[] {3, 1}) {
                var layout = TerrainAtlasCache.Layout.forSource(16, 16, sourceMips, 8, 15);
                check(layout.width() == 8 && layout.height() == 8 && layout.scaleShift() == 1,
                        "downscaled test layout 16->8 for sourceMips=" + sourceMips);
                try (var entry = TerrainAtlasCache.prepare(cacheDir, layout, sprites, resources, RELIEF);
                     var materials = new TerrainMaterialAtlas(sprites, resources, layout.mips(), RELIEF, layout.scaleShift())) {
                    var bounds = TerrainAtlasTransfer.spriteBounds(3, layout, entry.spriteBounds);
                    check(bounds.getShort(13) == layout.mips() && bounds.getInt(17) == 2
                                    && bounds.getLong(21) == 0x0000_0000_0004_0004L
                                    && bounds.getLong(29) == 0x0004_0000_0008_0004L,
                            "two-sided sprite gutters survive export downscaling");
                    long offset = TerrainAtlasCache.HEADER_BYTES;
                    for (int type : TerrainAtlas.TEXTURES) {
                        for (int mip = 0; mip < layout.mips(); mip++) {
                            int w = layout.width() >> mip;
                            int h = layout.height() >> mip;
                            var expected = TerrainAtlas.encodeRows(type, mip, layout.mips(), w, h, 0, h,
                                    sprites, materials, layout.scaleShift()).position(5 + BridgeWire.ATLAS_HEADER_BYTES);
                            var file = ByteBuffer.allocate(expected.remaining());
                            TerrainAtlasCache.read(entry.channel, file, offset);
                            offset += file.position();
                            check(file.flip().equals(expected),
                                    "downscaled cache vs encodeRows match type=" + type + " mip=" + mip + " srcMips=" + sourceMips);
                        }
                    }
                    long pbrOffset = TerrainAtlasCache.HEADER_BYTES + 2 * layout.textureBytes();
                    long pbrBytes = (long) layout.width() * layout.height() * Integer.BYTES;
                    try (var arena = new AtlasMappings()) {
                        var pbrSeg = arena.map(entry.channel, FileChannel.MapMode.READ_ONLY, pbrOffset, pbrBytes);
                        var emission = TerrainEmission.readColors(sprites, pbrSeg, layout.width(), resources, layout.scaleShift());
                        check(emission.keySet().equals(entry.emissionColors.keySet()),
                                "downscaled emission colors match cache for srcMips=" + sourceMips);
                    }
                }
            }
        }
    }

    private static void testQuirkyResourcePacks(Path working) throws Exception {
        Path packDir = working.resolve("quirky");
        writeRect(packDir, "stone_n", 32, 33, 0xff80_ee40);
        writeRect(packDir, "stone_s", 32, 33, 0xfec0_e600);
        writeRect(packDir, "magma_n", 16, 48, 0xff70_b080);

        Identifier stoneId = McResources.vanilla("block/stone");
        Identifier stoneNId = McResources.vanilla("block/stone_n");
        Identifier stoneSId = McResources.vanilla("block/stone_s");
        Identifier magmaId = McResources.vanilla("block/magma");
        Identifier oddId = McResources.vanilla("block/odd_3x3");
        Identifier orphanNId = McResources.vanilla("block/orphan_n");

        try (var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of(pack(packDir)));
             var stoneImg = new NativeImage(32, 32, false);
             var magmaImg = new NativeImage(16, 32, false);
             var oddImg = new NativeImage(3, 3, false)) {
            TestTextures.fill(stoneImg, 0, 0, 32, 32, ALBEDO);
            TestTextures.fill(magmaImg, 0, 0, 16, 32, 0xffff_8800);
            TestTextures.fill(oddImg, 0, 0, 3, 3, 0xff44_88cc);

            var stone = new TerrainAtlas.Sprite(stoneId, new NativeImage[] {stoneImg}, 0, 0, 32, 32, 0, 0, 0);
            var stoneN = new TerrainAtlas.Sprite(stoneNId, new NativeImage[] {stoneImg}, 0, 0, 32, 32, 0, 0, 0);
            var stoneS = new TerrainAtlas.Sprite(stoneSId, new NativeImage[] {stoneImg}, 0, 0, 32, 32, 0, 0, 0);
            var magma = new TerrainAtlas.Sprite(magmaId, new NativeImage[] {magmaImg}, 32, 0, 16, 16, 0, 0, 0, new int[] {0, 1});
            var odd = new TerrainAtlas.Sprite(oddId, new NativeImage[] {oddImg}, 48, 0, 3, 3, 0, 0, 0);
            var orphanN = new TerrainAtlas.Sprite(orphanNId, new NativeImage[] {oddImg}, 52, 0, 3, 3, 0, 0, 0);

            var sprites = List.of(stone, stoneN, stoneS, magma, odd, orphanN);
            var byName = new HashMap<Identifier, TerrainAtlas.Sprite>();
            for (var s : sprites) byName.put(s.name(), s);

            check(TerrainMaterialAtlas.isSidecarSprite(stoneNId, byName), "dummy _n sprite detected");
            check(TerrainMaterialAtlas.isSidecarSprite(stoneSId, byName), "dummy _s sprite detected");
            check(!TerrainMaterialAtlas.isSidecarSprite(stoneId, byName), "base stone sprite not sidecar");
            check(!TerrainMaterialAtlas.isSidecarSprite(orphanNId, byName), "orphan _n sprite without base is kept");

            var layout = new TerrainAtlasCache.Layout(64, 64, 4);
            try (var materials = new TerrainMaterialAtlas(sprites, resources, layout.mips(), RELIEF);
                 var entry = TerrainAtlasCache.prepare(Files.createDirectories(working.resolve("cache")),
                         layout, sprites, resources, RELIEF)) {
                int expectedStoneNormal = LabPbr.decodeNormal(0xff80_ee40) & 0xffffff;
                check((materials.tile(BridgeWire.NORMAL_ATLAS_ROWS, 0).sample(0, 0) & 0xffffff) == expectedStoneNormal,
                        "32x33 mismatched normal sidecar sampled cleanly");
                int expectedMagmaNormal = LabPbr.decodeNormal(0xff70_b080) & 0xffffff;
                check((materials.tile(BridgeWire.NORMAL_ATLAS_ROWS, 3).sample(0, 0) & 0xffffff) == expectedMagmaNormal,
                        "3-frame vertical animated sidecar sampled on 2-frame albedo");
                check((materials.tile(BridgeWire.PBR_ATLAS_ROWS, 0).sample(0, 0) & 0xffffff)
                                == (LabPbr.decodeSpecular(0xfec0_e600, 0x40) & 0xffffff),
                        "32x33 mismatched specular sidecar preserved");

                for (int type : TerrainAtlas.TEXTURES) {
                    for (int mip = 0; mip < layout.mips(); mip++) {
                        int w = layout.width() >> mip;
                        int h = layout.height() >> mip;
                        var frame = TerrainAtlas.encodeRows(type, mip, layout.mips(), w, h, 0, h, sprites, materials);
                        check(frame.remaining() == 5 + BridgeWire.ATLAS_HEADER_BYTES + w * h * Integer.BYTES,
                                "odd 3x3 & quirky sprites encoded cleanly at mip " + mip);
                    }
                }
                check(entry.shared && Files.isRegularFile(entry.path), "quirky pack prepared cache cleanly");
            }
        }
    }

    private static TestSidecar sprite(String path, int width, int height) {
        var image = new NativeImage(width, height, false);
        TestTextures.fill(image, 0, 0, width, height, 0xff80_80ff);
        return new TestSidecar(McResources.vanilla("block/" + path), new FrameSize(width, height), image);
    }

    private static void testSidecarMipAlignment() {
        var base = sprite("stone", 16, 16);
        var normal = sprite("stone_n", 33, 33);
        var specular = sprite("stone_s", 32, 33);
        var second = sprite("sand", 16, 16);
        var aligned = sprite("sand_n", 32, 48);
        List<SpriteContents> originals = List.of(normal, base, specular, second, aligned);
        check(TerrainMipAlignment.align(originals, 0) == originals, "respect disabled mipmaps");
        List<SpriteContents> compatible = List.of(base, second, aligned);
        check(TerrainMipAlignment.align(compatible, 4) == compatible, "compatible atlas needs no changes");
        var stitched = TerrainMipAlignment.align(originals, 4);
        try {
            check(stitched.size() == originals.size(), "keep every sprite");
            check(normal.closes == 1 && specular.closes == 1 && base.closes == 0 && aligned.closes == 0,
                    "only replaced vanilla sprite images were released");
            for (int i = 0; i < stitched.size(); i++) {
                var sprite = stitched.get(i);
                check(sprite.name().equals(originals.get(i).name()), "keep sprite order and identifiers");
                if (i == 0 || i == 2) {
                    check(sprite.width() == 32 && sprite.height() == 32, "33x33 and 32x33 align to 32x32");
                } else {
                    check(sprite == originals.get(i), "keep albedo and mip-compatible sidecars untouched");
                }
                sprite.increaseMipLevel(4);
            }
        } finally {
            stitched.forEach(SpriteContents::close);
        }
        try (var orphan = sprite("orphan_n", 33, 33);
             var ordinary = sprite("odd", 33, 33);
             var other = sprite("test", 16, 16);
             var paired = sprite("test_n", 33, 33);
             var sheet = new TestSidecar(McResources.vanilla("block/test_s"),
                     new FrameSize(33, 33), new NativeImage(33, 66, true))) {
            for (var limit : List.of(orphan, ordinary, sheet)) {
                List<SpriteContents> preserve = List.of(paired, other, limit);
                check(TerrainMipAlignment.align(preserve, 4) == preserve, "skip ineffective alignment for " + limit.name());
            }
        }
        var limited = sprite("stone", 8, 8);
        var near = sprite("stone_s", 24, 24);
        var odd = sprite("stone_n", 25, 25);
        var reduced = TerrainMipAlignment.align(List.of(near, odd, limited), 4);
        try {
            check(reduced.get(0) == near && reduced.get(1).width() == 24 && reduced.get(1).height() == 24
                    && reduced.get(2) == limited, "only resize to the mip level achievable by the actual albedo");
        } finally {
            reduced.forEach(SpriteContents::close);
        }
    }

    private static void testDynamicScaleAndWidePatches() {
        check(DynamicTextureStream.computeScaleShift(8192, 8192,
                        BridgeWire.MAX_ATLAS_EDGE, BridgeWire.MAX_DYNAMIC_TEXTURE_PIXELS) == 0,
                "8192x8192 fits 64Mi pixel extended cap without downscale");
        check(DynamicTextureStream.computeScaleShift(8192, 8192,
                        BridgeWire.LEGACY_MAX_ATLAS_EDGE, BridgeWire.LEGACY_MAX_DYNAMIC_TEXTURE_PIXELS) == 2,
                "8192x8192 downscales by 4x (2048x2048) to fit 4Mi legacy pixel cap");
        check(DynamicTextureStream.computeScaleShift(16384, 16384,
                        BridgeWire.MAX_ATLAS_EDGE, BridgeWire.MAX_DYNAMIC_TEXTURE_PIXELS) == 1,
                "16384x16384 downscales to 8192x8192 (64Mi px) under extended pixel cap");
        check(DynamicTextureStream.computeScaleShift(32768, 1024,
                        BridgeWire.MAX_ATLAS_EDGE, BridgeWire.MAX_DYNAMIC_TEXTURE_PIXELS) == 1,
                "32768x1024 downscales edge to 16384 under extended edge cap");
        check(DynamicTextureStream.scaledEdge(33, 1) == 17 && DynamicTextureStream.scaledEdge(32, 1) == 16,
                "scaledEdge rounds up odd dimensions and stays >= 1");

        for (int ds : new int[] {0, 1, 2}) {
            int width = 16384;
            int height = ds == 2 ? 16 : 32;
            List<AtlasPatchStream.Region> bands = new ArrayList<>();
            AtlasPatchStream.splitRegion(bands, 0, 0, 0, width, height, ds, ds);
            check(bands.size() > 1, "16384-wide patch splits cleanly across packets for ds=" + ds);
            long area = 0;
            for (var band : bands) {
                check(band.pixelBytes() + BridgeWire.ATLAS_PATCH_HEADER_BYTES + BridgeWire.ATLAS_PATCH_REGION_BYTES
                        <= BridgeWire.ATLAS_PACKET_BYTES, "16384-wide patch region within TCP packet budget");
                check(band.source(width << ds, height << ds).pixelBytes() <= 4 * 1024 * 1024,
                        "downsampled patch readback within 4 MiB staging budget for ds=" + ds);
                area += (long) band.width() * band.height();
            }
            check(area == (long) width * height, "split patch regions cover exact sprite area for ds=" + ds);
        }
    }

    private static void writeRect(Path pack, String id, int width, int height, int argb) throws Exception {
        var image = new BufferedImage(width, height, BufferedImage.TYPE_4BYTE_ABGR);
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                image.setRGB(x, y, argb);
            }
        }
        Path path = pack.resolve("assets/minecraft/textures/block/" + id + ".png");
        Files.createDirectories(path.getParent());
        check(ImageIO.write(image, "PNG", path.toFile()), "PNG writer available");
    }

    private static void testDiskCache(Path working, Path high, MultiPackResourceManager resources,
                                      List<TerrainAtlas.Sprite> sprites) throws Exception {
        var layout = new TerrainAtlasCache.Layout(16, 8, 2);
        Path cache = Files.createTempDirectory(working, "atlas-cache-");
        byte[] initialKey;
        byte[] initialChecksum;
        Path initialFile;
        try (var cold = TerrainAtlasCache.prepare(cache, layout, sprites, resources, RELIEF);
             var materials = new TerrainMaterialAtlas(sprites, resources, 2, RELIEF)) {
            check(cold.shared && Files.isRegularFile(cold.path), "cold atlas cache committed");
            initialKey = cold.key;
            initialChecksum = cold.checksum;
            initialFile = cold.path;
            long offset = TerrainAtlasCache.HEADER_BYTES;
            for (int type : TerrainAtlas.TEXTURES) {
                for (int mip = 0; mip < layout.mips(); ++mip) {
                    int width = layout.width() >> mip;
                    int height = layout.height() >> mip;
                    var expected = TerrainAtlas.encodeRows(type, mip, layout.mips(), width, height, 0, height,
                            sprites, materials).position(5 + BridgeWire.ATLAS_HEADER_BYTES);
                    var file = ByteBuffer.allocate(expected.remaining());
                    TerrainAtlasCache.read(cold.channel, file, offset);
                    offset += file.position();
                    check(file.flip().equals(expected), "disk and row atlas pixels match for " + type + " mip " + mip);
                }
            }
        }
        var oldWriteTime = Files.getLastModifiedTime(initialFile);
        try (var warm = TerrainAtlasCache.prepare(cache, layout, sprites, resources, RELIEF)) {
            check(warm.path.equals(initialFile) && Arrays.equals(warm.checksum, initialChecksum)
                    && Files.getLastModifiedTime(warm.path).equals(oldWriteTime), "warm cache reused in place");
            check(warm.spriteBounds.equals(sprites.stream().map(TerrainAtlas.Sprite::bounds).toList()),
                    "warm cache reconstructs bounds from the active sprite layout");
            testAtlasTransfer(warm);
            testAtlasRows(warm);
        }
        try (var damaged = Files.newByteChannel(initialFile, StandardOpenOption.WRITE)) {
            damaged.position(TerrainAtlasCache.HEADER_BYTES);
            damaged.write(ByteBuffer.wrap(new byte[] {31}));
        }
        try (var repaired = TerrainAtlasCache.prepare(cache, layout, sprites, resources, RELIEF)) {
            check(repaired.path.equals(initialFile) && Arrays.equals(repaired.checksum, initialChecksum), "corrupt cache repaired");
        }
        Files.delete(initialFile);
        try (var recovered = TerrainAtlasCache.prepare(cache, layout, sprites, resources, RELIEF)) {
            check(recovered.path.equals(initialFile) && Arrays.equals(recovered.checksum, initialChecksum), "missing cache rebuilt");
        }
        write(high, "stone_s", 8, 0xff00_0000, 0x0c40_f100);
        try (var changed = TerrainAtlasCache.prepare(cache, layout, sprites, resources, RELIEF)) {
            check(!Arrays.equals(changed.key, initialKey) && !Arrays.equals(changed.checksum, initialChecksum),
                    "editing a sidecar in a pack with the same name changed atlas identity and pixels");
            try (var scratch = TerrainAtlasCache.prepare(null, layout, sprites, resources, RELIEF)) {
                check(!scratch.shared && Arrays.equals(scratch.key, changed.key)
                        && Arrays.equals(scratch.checksum, changed.checksum), "private fallback contains identical pixels");
                testAtlasRows(scratch);
                initialFile = scratch.path;
            }
            check(!Files.exists(initialFile), "private fallback cleaned up");
        }
        System.out.println("Terrain cache cold, warm, corruption, missing, same-name edit and private fallback passed");
    }

    private static PathPackResources pack(Path path) {
        String name = path.getFileName().toString();
        return TestPacks.open(name, path);
    }

    private static void write(Path pack, String id, int size, int fallback, int firstFrame) throws Exception {
        write(pack, "minecraft", id, size, fallback, firstFrame);
    }

    private static void write(Path pack, String namespace, String id, int size, int fallback, int firstFrame) throws Exception {
        var image = new BufferedImage(size, size, BufferedImage.TYPE_4BYTE_ABGR);
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                image.setRGB(x, y, x >= size / 2 && y >= size / 2 ? firstFrame : fallback);
            }
        }
        Path path = pack.resolve("assets/" + namespace + "/textures/block/" + id + ".png");
        Files.createDirectories(path.getParent());
        check(ImageIO.write(image, "PNG", path.toFile()), "PNG writer available");
    }

    private static void checkRows(int type, int mip, int width, int height, List<TerrainAtlas.Sprite> sprites,
                                  TerrainMaterialAtlas materials, Pixel expected) {
        int firstRow = 1;
        int rows = height - firstRow;
        var frame = TerrainAtlas.encodeRows(type, mip, 2, width, height, firstRow, rows, sprites, materials);
        check(frame.getInt() == 1 + 12 + width * rows * 4 && Byte.toUnsignedInt(frame.get()) == type, "frame header");
        check(frame.getShort() == mip && frame.getShort() == 2 && frame.getShort() == width && frame.getShort() == height
                && frame.getShort() == firstRow && frame.getShort() == rows, "shared atlas layout");
        frame.order(ByteOrder.LITTLE_ENDIAN);
        for (int y = firstRow; y < height; y++) {
            for (int x = 0; x < width; x++) {
                int pixel = frame.getInt();
                check(pixel == expected.get(x, y), "BGRA packet " + type + " mip " + mip + " pixel " + x + "," + y
                        + " was " + Integer.toHexString(pixel) + " expected " + Integer.toHexString(expected.get(x, y)));
            }
        }
        check(!frame.hasRemaining(), "frame ended at advertised size");
    }

    private static void check(boolean condition, String detail) {
        if (!condition) {
            throw new AssertionError(detail);
        }
    }

    @FunctionalInterface
    private interface Pixel {
        int get(int x, int y);
    }
}
