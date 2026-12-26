package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.Holder;
import net.minecraft.core.IdMap;
import net.minecraft.core.registries.Registries;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.PalettedContainer;
import net.minecraft.world.level.chunk.PalettedContainerRO;

record McPalettes(IdMap<Holder<Biome>> ids) {
    static McPalettes of(ClientLevel level) {
        return new McPalettes(level.registryAccess().registryOrThrow(Registries.BIOME).asHolderIdMap());
    }
    PalettedContainerRO.PackedData<BlockState> blocks(LevelChunkSection s) {
        return s.getStates().pack(Block.BLOCK_STATE_REGISTRY, PalettedContainer.Strategy.SECTION_STATES);
    }
    PalettedContainerRO.PackedData<Holder<Biome>> biomes(LevelChunkSection s) {
        return s.getBiomes().pack(ids, PalettedContainer.Strategy.SECTION_BIOMES);
    }
}
