package dev.minecraftue.bridge;

import net.minecraft.SharedConstants;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.BlockPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.core.registries.Registries;
import net.minecraft.resources.Identifier;
import net.minecraft.resources.ResourceKey;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LevelHeightAccessor;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.Biomes;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.chunk.LevelChunkSection;

/** The bridge always uses inclusive section limits and Minecraft's packed X/Z convention. */
public final class McWorld {
    private McWorld() {}
    static int x(ChunkPos pos) { return pos.x; }
    static int z(ChunkPos pos) { return pos.z; }
    static long pack(ChunkPos pos) { return pos.toLong(); }
    static long pack(int x, int z) { return ChunkPos.asLong(x, z); }
    static ChunkPos unpack(long key) { return new ChunkPos(key); }
    static int minY(LevelHeightAccessor level) { return level.getMinBuildHeight(); }
    static int minSection(LevelHeightAccessor level) { return level.getMinSection(); }
    static int maxSection(LevelHeightAccessor level) { return level.getMaxSection() - 1; }
    public static Identifier id(ResourceKey<?> key) { return key.location(); }
    static int dataVersion() { return SharedConstants.getCurrentVersion().getDataVersion().getVersion(); }
    static Biome biome(ClientLevel level, Identifier id) {
        var registry = level.registryAccess().registryOrThrow(Registries.BIOME);
        return registry.getHolder(ResourceKey.create(Registries.BIOME, id)).orElseGet(() -> registry.getHolderOrThrow(Biomes.PLAINS)).value();
    }
    static Block block(Identifier id) { return BuiltInRegistries.BLOCK.get(id); }
    static Biome.Precipitation precipitation(Biome biome, BlockPos pos, int seaLevel) {
        return biome.getPrecipitationAt(pos);
    }
    static LevelChunkSection snapshot(LevelChunkSection section) {
        var source = section.getBiomes();
        var copy = source.recreate();
        for (int y = 0; y < 4; y++) for (int z = 0; z < 4; z++) for (int x = 0; x < 4; x++) {
            copy.set(x, y, z, source.get(x, y, z));
        }
        return new LevelChunkSection(section.getStates().copy(), copy);
    }
    static boolean lightReady(net.minecraft.world.level.lighting.LevelLightEngine light, ChunkPos pos, int section) {
        return light.lightOnInSection(net.minecraft.core.SectionPos.of(pos, section));
    }
}
