package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.Holder;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.PalettedContainerRO;
import net.minecraft.world.level.chunk.PalettedContainerFactory;

record McPalettes(PalettedContainerFactory factory) {
    static McPalettes of(ClientLevel level) { return new McPalettes(level.palettedContainerFactory()); }
    PalettedContainerRO.PackedData<BlockState> blocks(LevelChunkSection s) {
        return s.getStates().pack(factory.blockStatesStrategy());
    }
    PalettedContainerRO.PackedData<Holder<Biome>> biomes(LevelChunkSection s) {
        return s.getBiomes().pack(factory.biomeStrategy());
    }
}
