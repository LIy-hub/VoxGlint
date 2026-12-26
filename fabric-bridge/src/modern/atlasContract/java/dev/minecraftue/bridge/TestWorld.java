package dev.minecraftue.bridge;

import net.minecraft.core.BlockPos;
import net.minecraft.core.Holder;
import net.minecraft.core.Registry;
import net.minecraft.core.RegistryAccess;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.core.registries.Registries;
import net.minecraft.resources.ResourceKey;
import net.minecraft.server.packs.resources.ResourceManager;
import net.minecraft.tags.FluidTags;
import net.minecraft.tags.TagLoader;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LevelHeightAccessor;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.PalettedContainer;
import net.minecraft.world.level.chunk.PalettedContainerFactory;
import net.minecraft.world.level.chunk.ProtoChunk;
import net.minecraft.world.level.chunk.UpgradeData;
import net.minecraft.world.level.material.Fluid;

import java.util.List;
import java.util.Map;

record TestWorld(PalettedContainerFactory factory) {
    TestWorld(Registry<Biome> registry) {
        this(PalettedContainerFactory.create(new RegistryAccess.ImmutableRegistryAccess(List.of(registry))));
    }
    McPalettes palettes() { return new McPalettes(factory); }
    static Holder<Biome> biome(Registry<Biome> registry, ResourceKey<Biome> key) {
        return registry.getOrThrow(key);
    }
    LevelChunkSection section() { return new LevelChunkSection(factory); }
    PalettedContainer<Holder<Biome>> biomePalette() { return factory.createForBiomes(); }
    LevelChunkSection section(PalettedContainer<Holder<Biome>> biomes) {
        return new LevelChunkSection(factory.createForBlockStates(), biomes);
    }
    int biomeStep() {
        return switch (factory.biomeStrategy().entryCount()) {
            case 64 -> 1;
            case 4096 -> 4;
            default -> throw new AssertionError("Unexpected Minecraft biome volume");
        };
    }
    static ProtoChunk chunk(ChunkPos pos, LevelHeightAccessor height, Registry<Biome> biomes) {
        return new ProtoChunk(pos, UpgradeData.EMPTY, height, new TestWorld(biomes).factory(), null);
    }
    static void place(ProtoChunk chunk, BlockPos at, Block block) {
        chunk.setBlockState(at, block.defaultBlockState(), 0);
    }
    static void water(List<Holder<Fluid>> fluids) {
        BuiltInRegistries.FLUID.prepareTagReload(new TagLoader.LoadResult<>(Registries.FLUID,
                Map.of(FluidTags.WATER, fluids))).apply();
    }
    static void blocks(ResourceManager packs) {
        var blocks = new RegistryAccess.ImmutableRegistryAccess(List.of(BuiltInRegistries.BLOCK));
        TagLoader.loadTagsForExistingRegistries(packs, blocks).forEach(Registry.PendingTags::apply);
    }
}
