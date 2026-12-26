package dev.minecraftue.bridge;

import net.minecraft.core.BlockPos;
import net.minecraft.core.Holder;
import net.minecraft.core.Registry;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.core.registries.Registries;
import net.minecraft.resources.ResourceKey;
import net.minecraft.server.packs.resources.ResourceManager;
import net.minecraft.tags.FluidTags;
import net.minecraft.tags.TagKey;
import net.minecraft.tags.TagLoader;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LevelHeightAccessor;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.Biomes;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.PalettedContainer;
import net.minecraft.world.level.chunk.ProtoChunk;
import net.minecraft.world.level.chunk.UpgradeData;
import net.minecraft.world.level.material.Fluid;

import java.util.List;
import java.util.Map;

record TestWorld(Registry<Biome> registry) {
    McPalettes palettes() { return new McPalettes(registry.asHolderIdMap()); }
    static Holder<Biome> biome(Registry<Biome> registry, ResourceKey<Biome> key) {
        return registry.getHolderOrThrow(key);
    }
    LevelChunkSection section() { return new LevelChunkSection(registry); }
    PalettedContainer<Holder<Biome>> biomePalette() {
        return new PalettedContainer<>(registry.asHolderIdMap(), biome(registry, Biomes.PLAINS),
                PalettedContainer.Strategy.SECTION_BIOMES);
    }
    LevelChunkSection section(PalettedContainer<Holder<Biome>> biomes) {
        return new LevelChunkSection(section().getStates(), biomes);
    }
    int biomeStep() { return 1; } // 4 x 4 x 4 quart cells in a section
    static ProtoChunk chunk(ChunkPos pos, LevelHeightAccessor height, Registry<Biome> biomes) {
        return new ProtoChunk(pos, UpgradeData.EMPTY, height, biomes, null);
    }
    static void place(ProtoChunk chunk, BlockPos at, Block block) {
        chunk.setBlockState(at, block.defaultBlockState(), false);
    }
    static void water(List<Holder<Fluid>> fluids) {
        BuiltInRegistries.FLUID.bindTags(Map.of(FluidTags.WATER, fluids));
    }
    static void blocks(ResourceManager packs) {
        var registry = BuiltInRegistries.BLOCK;
        var tags = new TagLoader<Holder<Block>>(id ->
                registry.getHolder(ResourceKey.create(Registries.BLOCK, id)), TestTerrain.BLOCK_TAGS).loadAndBuild(packs);
        Map<TagKey<Block>, List<Holder<Block>>> bound = new java.util.HashMap<>();
        tags.forEach((name, values) -> bound.put(TagKey.create(Registries.BLOCK, name), List.copyOf(values)));
        registry.bindTags(bound);
    }
}
