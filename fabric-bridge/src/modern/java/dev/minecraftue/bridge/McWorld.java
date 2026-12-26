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
    static int x(ChunkPos pos) { return pos.x(); }
    static int z(ChunkPos pos) { return pos.z(); }
    static long pack(ChunkPos pos) { return pos.pack(); }
    static long pack(int x, int z) { return ChunkPos.pack(x, z); }
    static ChunkPos unpack(long key) { return ChunkPos.unpack(key); }
    static int minY(LevelHeightAccessor level) { return level.getMinY(); }
    static int minSection(LevelHeightAccessor level) { return level.getMinSectionY(); }
    static int maxSection(LevelHeightAccessor level) { return level.getMaxSectionY(); }
    public static Identifier id(ResourceKey<?> key) { return key.identifier(); }
    static int dataVersion() { return SharedConstants.getCurrentVersion().dataVersion().version(); }
    static Biome biome(ClientLevel level, Identifier id) {
        var registry = level.registryAccess().lookupOrThrow(Registries.BIOME);
        return registry.get(id).orElseGet(() -> registry.getOrThrow(Biomes.PLAINS)).value();
    }
    static Block block(Identifier id) { return BuiltInRegistries.BLOCK.getValue(id); }
    static Biome.Precipitation precipitation(Biome biome, BlockPos pos, int seaLevel) {
        return biome.getPrecipitationAt(pos, seaLevel);
    }
    static LevelChunkSection snapshot(LevelChunkSection section) { return section.copy(); }
    static boolean lightReady(net.minecraft.world.level.lighting.LevelLightEngine light, ChunkPos pos, int section) {
        return light.lightOnInColumn(net.minecraft.core.SectionPos.getZeroNode(x(pos), z(pos)));
    }
}
