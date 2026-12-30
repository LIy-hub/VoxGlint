package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.resources.MultiPackResourceManager;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.stream.IntStream;

/** Generate the actual wire packets for the UE material gallery, without a saved world. */
final class MaterialGallery {
    // The original 24 entries stay first; the extended library is independently testable.
    static final String[] BASE_NAMES = ("stone cobblestone deepslate deepslate_top stone_bricks dirt grass_block_top "
            + "grass_block_side grass_block_side_overlay sand oak_log oak_log_top oak_planks oak_leaves "
            + "bricks white_concrete iron_block gold_block oxidized_copper diamond_ore obsidian "
            + "ice glowstone magma ").trim().split(" ");
    static final String[] NAMES = ("stone cobblestone deepslate deepslate_top stone_bricks dirt grass_block_top grass_block_side "
            + "grass_block_side_overlay sand oak_log oak_log_top oak_planks oak_leaves bricks white_concrete iron_block "
            + "gold_block oxidized_copper diamond_ore obsidian ice glowstone magma acacia_planks acacia_log "
            + "acacia_log_top stripped_acacia_log stripped_acacia_log_top birch_planks birch_log birch_log_top "
            + "stripped_birch_log stripped_birch_log_top cherry_planks cherry_log cherry_log_top stripped_cherry_log "
            + "stripped_cherry_log_top dark_oak_planks dark_oak_log dark_oak_log_top stripped_dark_oak_log "
            + "stripped_dark_oak_log_top jungle_planks jungle_log jungle_log_top stripped_jungle_log "
            + "stripped_jungle_log_top mangrove_planks mangrove_log mangrove_log_top stripped_mangrove_log "
            + "stripped_mangrove_log_top pale_oak_planks pale_oak_log pale_oak_log_top stripped_pale_oak_log "
            + "stripped_pale_oak_log_top poplar_planks poplar_log poplar_log_top stripped_poplar_log "
            + "stripped_poplar_log_top spruce_planks spruce_log spruce_log_top stripped_spruce_log "
            + "stripped_spruce_log_top stripped_oak_log stripped_oak_log_top crimson_planks crimson_stem_top "
            + "stripped_crimson_stem stripped_crimson_stem_top warped_planks warped_stem_top stripped_warped_stem "
            + "stripped_warped_stem_top andesite diorite granite tuff end_stone basalt_side basalt_top smooth_basalt "
            + "blackstone blackstone_top cobbled_deepslate mossy_cobblestone polished_andesite polished_diorite "
            + "polished_granite polished_deepslate polished_tuff polished_blackstone polished_basalt_side "
            + "polished_basalt_top smooth_stone smooth_stone_slab_side mossy_stone_bricks cracked_stone_bricks "
            + "deepslate_bricks cracked_deepslate_bricks deepslate_tiles cracked_deepslate_tiles tuff_bricks "
            + "polished_blackstone_bricks cracked_polished_blackstone_bricks nether_bricks cracked_nether_bricks "
            + "red_nether_bricks end_stone_bricks mud_bricks prismarine_bricks quartz_bricks purpur_block sandstone "
            + "sandstone_bottom sandstone_top cut_sandstone red_sandstone red_sandstone_bottom red_sandstone_top "
            + "cut_red_sandstone quartz_block_bottom quartz_block_side quartz_block_top quartz_pillar_side "
            + "quartz_pillar_top purpur_pillar_side purpur_pillar_top copper_block exposed_copper weathered_copper "
            + "cut_copper exposed_cut_copper weathered_cut_copper oxidized_cut_copper chiseled_copper "
            + "exposed_chiseled_copper weathered_chiseled_copper oxidized_chiseled_copper iron_ore deepslate_iron_ore "
            + "gold_ore deepslate_gold_ore copper_ore deepslate_copper_ore nether_gold_ore nether_quartz_ore coal_ore "
            + "deepslate_coal_ore lapis_ore deepslate_lapis_ore redstone_ore deepslate_redstone_ore emerald_ore "
            + "deepslate_emerald_ore deepslate_diamond_ore raw_iron_block raw_gold_block raw_copper_block "
            + "netherite_block diamond_block emerald_block lapis_block coal_block redstone_block amethyst_block "
            + "budding_amethyst orange_concrete magenta_concrete light_blue_concrete yellow_concrete lime_concrete "
            + "pink_concrete gray_concrete light_gray_concrete cyan_concrete purple_concrete blue_concrete "
            + "brown_concrete green_concrete red_concrete black_concrete white_wool orange_wool magenta_wool "
            + "light_blue_wool yellow_wool lime_wool pink_wool gray_wool light_gray_wool cyan_wool purple_wool "
            + "blue_wool brown_wool green_wool red_wool black_wool terracotta white_terracotta orange_terracotta "
            + "magenta_terracotta light_blue_terracotta yellow_terracotta lime_terracotta pink_terracotta "
            + "gray_terracotta light_gray_terracotta cyan_terracotta purple_terracotta blue_terracotta brown_terracotta "
            + "green_terracotta red_terracotta black_terracotta red_sand clay snow coarse_dirt rooted_dirt gravel "
            + "bamboo_block bamboo_block_top stripped_bamboo_block stripped_bamboo_block_top bamboo_planks "
            + "bamboo_mosaic barrel_bottom beehive_end beehive_side composter_bottom composter_side "
            + "chiseled_bookshelf_side chiseled_bookshelf_top white_glazed_terracotta orange_glazed_terracotta "
            + "magenta_glazed_terracotta light_blue_glazed_terracotta yellow_glazed_terracotta lime_glazed_terracotta "
            + "pink_glazed_terracotta gray_glazed_terracotta light_gray_glazed_terracotta cyan_glazed_terracotta "
            + "purple_glazed_terracotta blue_glazed_terracotta brown_glazed_terracotta green_glazed_terracotta "
            + "red_glazed_terracotta black_glazed_terracotta chiseled_deepslate chiseled_nether_bricks "
            + "chiseled_polished_blackstone chiseled_quartz_block chiseled_quartz_block_top chiseled_red_sandstone "
            + "chiseled_sandstone chiseled_stone_bricks chiseled_tuff chiseled_tuff_top chiseled_tuff_bricks "
            + "chiseled_tuff_bricks_top chiseled_cinnabar chiseled_sulfur chiseled_resin_bricks cinnabar_bricks "
            + "sulfur_bricks resin_bricks calcite dripstone_block netherrack bedrock dark_prismarine cinnabar sulfur "
            + "packed_mud polished_cinnabar polished_sulfur resin_block ancient_debris_side ancient_debris_top anvil "
            + "cauldron_inner cauldron_side hopper_inside hopper_outside gilded_blackstone lodestone_side lodestone_top "
            + "reinforced_deepslate_bottom reinforced_deepslate_side reinforced_deepslate_top iron_door_bottom "
            + "copper_door_bottom exposed_copper_door_bottom weathered_copper_door_bottom oxidized_copper_door_bottom "
            + "blast_furnace_front blast_furnace_side blast_furnace_top white_concrete_powder orange_concrete_powder "
            + "magenta_concrete_powder light_blue_concrete_powder yellow_concrete_powder lime_concrete_powder "
            + "pink_concrete_powder gray_concrete_powder light_gray_concrete_powder cyan_concrete_powder "
            + "purple_concrete_powder blue_concrete_powder brown_concrete_powder green_concrete_powder "
            + "red_concrete_powder black_concrete_powder white_bed_foot_up white_bed_head_up orange_bed_foot_up "
            + "orange_bed_head_up magenta_bed_foot_up magenta_bed_head_up light_blue_bed_foot_up light_blue_bed_head_up "
            + "yellow_bed_foot_up yellow_bed_head_up lime_bed_foot_up lime_bed_head_up pink_bed_foot_up "
            + "pink_bed_head_up gray_bed_foot_up gray_bed_head_up light_gray_bed_foot_up light_gray_bed_head_up "
            + "cyan_bed_foot_up cyan_bed_head_up purple_bed_foot_up purple_bed_head_up blue_bed_foot_up "
            + "blue_bed_head_up brown_bed_foot_up brown_bed_head_up green_bed_foot_up green_bed_head_up red_bed_foot_up "
            + "red_bed_head_up black_bed_foot_up black_bed_head_up podzol_side podzol_top mycelium_side mycelium_top "
            + "dirt_path_top farmland farmland_moist mud soul_sand soul_soil moss_block pale_moss_block crimson_nylium "
            + "crimson_nylium_side warped_nylium warped_nylium_side grass_block_snow red_mushroom_block "
            + "brown_mushroom_block mushroom_block_inside mushroom_stem nether_wart_block warped_wart_block "
            + "brain_coral_block bubble_coral_block horn_coral_block fire_coral_block tube_coral_block "
            + "dead_brain_coral_block dead_bubble_coral_block dead_horn_coral_block dead_fire_coral_block "
            + "dead_tube_coral_block sponge wet_sponge hay_block_side hay_block_top bone_block_side bone_block_top "
            + "honeycomb_block dried_kelp_bottom dried_kelp_side dried_kelp_top melon_side melon_top pumpkin_side "
            + "pumpkin_top packed_ice blue_ice barrel_side barrel_top barrel_top_open bee_nest_bottom bee_nest_front "
            + "bee_nest_front_honey bee_nest_side bee_nest_top beehive_front beehive_front_honey bookshelf "
            + "chiseled_bookshelf_empty chiseled_bookshelf_occupied cartography_table_side1 cartography_table_side2 "
            + "cartography_table_side3 cartography_table_top crafting_table_front crafting_table_side "
            + "crafting_table_top fletching_table_front fletching_table_side fletching_table_top lectern_base "
            + "lectern_front lectern_sides lectern_top loom_bottom loom_front loom_side loom_top note_block "
            + "jukebox_side jukebox_top muddy_mangrove_roots_side muddy_mangrove_roots_top birch_door_bottom "
            + "birch_door_top birch_trapdoor bamboo_door_bottom crimson_door_bottom crimson_door_top "
            + "dark_oak_door_bottom dark_oak_door_top dark_oak_trapdoor jungle_door_bottom mangrove_door_bottom "
            + "mangrove_door_top oak_door_bottom pale_oak_door_bottom pale_oak_door_top pale_oak_trapdoor "
            + "poplar_door_bottom spruce_door_bottom spruce_door_top spruce_trapdoor warped_door_bottom warped_door_top "
            + "suspicious_gravel_0 suspicious_gravel_1 suspicious_gravel_2 suspicious_gravel_3 suspicious_sand_0 "
            + "suspicious_sand_1 suspicious_sand_2 suspicious_sand_3 enchanting_table_bottom stonecutter_bottom "
            + "furnace_front furnace_side furnace_top observer_back observer_front observer_side observer_top "
            + "piston_bottom piston_inner piston_side crafter_bottom crafter_east crafter_north crafter_south "
            + "crafter_top crafter_west dispenser_front dispenser_front_vertical dropper_front dropper_front_vertical "
            + "brewing_stand_base stonecutter_top smithing_table_front smithing_table_side smithing_table_top "
            + "smithing_table_bottom smoker_bottom smoker_front smoker_side smoker_top carved_pumpkin dragon_egg "
            + "target_side target_top bed_down ").trim().split(" ");

    public static void main(String[] args) throws Exception {
        var sprites = new ArrayList<TerrainAtlas.Sprite>();
        String pack = System.getProperty("galleryPack");
        boolean expanded = pack == null;
        int batch = Integer.getInteger("galleryBatch", -1);
        if (batch < -1 || batch >= (NAMES.length + 23) / 24) throw new IllegalArgumentException("galleryBatch");
        String[] chosen = batch < 0 ? BASE_NAMES : java.util.Arrays.copyOfRange(NAMES, batch * 24, Math.min(NAMES.length, (batch + 1) * 24));
        if (batch >= 0) {
            if (Files.exists(Path.of(args[0])) || Files.exists(Path.of(args[0] + ".json")))
                throw new IllegalArgumentException("Use a fresh gallery output path for batch export");
            System.out.println("Gallery texture order: " + String.join(",", chosen));
            // Keep the established fixture renderer default batch unchanged.
        }
        int pitch = expanded ? 128 : 32;
        var manifestTiles = new ArrayList<String>();
        String floorJson = null;
        try (var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES,
                expanded ? List.of() : List.of(TestPacks.open("gallery", Path.of(pack))))) {
            var ordered = new ArrayList<>(List.of(chosen));
            if (batch >= 0) ordered.add("stone_bricks");
            for (int index = 0; index < ordered.size(); index++) {
                String name = ordered.get(index);
                boolean floor = batch >= 0 && index == chosen.length;
                int i = floor ? 24 : index;
                String file = "assets/minecraft/textures/block/" + name + ".png";
                try (var input = expanded || !Files.exists(Path.of(pack, file))
                        ? MaterialGallery.class.getResourceAsStream("/" + file) : Files.newInputStream(Path.of(pack, file))) {
                    if (input == null) throw new IllegalStateException("Missing gallery texture: " + name);
                    var image = NativeImage.read(input);
                    var id = McResources.vanilla("block/" + name);
                    if (batch >= 0 && expanded && VanillaPbr.match(id, image) == null) {
                        image.close();
                        throw new IllegalStateException("Gallery candidate fingerprint mismatch: " + name);
                    }
                    if (expanded && image.getHeight() == 16 && VanillaPbr.match(id, image) != null) {
                        try (var original = image) {
                            image = VanillaPbr.expand(original);
                        }
                    }
                    int edge = image.getWidth();
                    String tileJson = "{\"name\":\"" + name + "\",\"edge\":" + edge + "}";
                    if (floor) floorJson = "{\"index\":24,\"name\":\"" + name + "\",\"edge\":" + edge + "}";
                    else manifestTiles.add(tileJson);
                    sprites.add(new TerrainAtlas.Sprite(id, new NativeImage[]{image},
                            i % 8 * pitch, i / 8 * pitch, edge, edge, (pitch-edge)/2, 0, 0,
                            IntStream.range(0, image.getHeight() / edge).toArray()));
                }
            }
            var digest = java.security.MessageDigest.getInstance("SHA-256");
            try (var maps = new TerrainMaterialAtlas(sprites, resources, 1, TerrainReliefSettings.DEFAULT);
                 var output = new java.security.DigestOutputStream(Files.newOutputStream(Path.of(args[0])), digest)) {
                for (int kind : new int[]{BridgeWire.ATLAS_ROWS, BridgeWire.NORMAL_ATLAS_ROWS, BridgeWire.PBR_ATLAS_ROWS}) {
                    var packet = TerrainAtlas.encodeRows(kind, 0, 1, 8*pitch, 4*pitch, 0, 4*pitch, sprites, maps);
                    byte[] bytes = new byte[packet.remaining()];
                    packet.get(bytes);
                    output.write(bytes);
                }
            }
            if (batch >= 0) {
                if (floorJson == null) throw new IllegalStateException("Gallery floor absent");
                String hash = java.util.HexFormat.of().formatHex(digest.digest());
                Files.writeString(Path.of(args[0] + ".json"),
                        "{\"schema\":1,\"atlas_sha256\":\"" + hash + "\",\"batch\":" + batch + ",\"width\":" + (8*pitch)
                        + ",\"height\":" + (4*pitch) + ",\"pitch\":" + pitch
                        + ",\"tiles\":[" + String.join(",", manifestTiles) + "],\"floor\":" + floorJson + "}\n");
            }
        } finally {
            for (var sprite : sprites) sprite.images()[0].close();
        }
    }
}
