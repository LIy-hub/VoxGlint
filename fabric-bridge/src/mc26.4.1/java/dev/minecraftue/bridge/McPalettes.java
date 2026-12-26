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
        // The renderer cache is a 4^3 volume. Sample the center of each cell, never mutate the game section.
        var compact = factory.createForNoiseBiomes();
        for (int y = 0; y < 4; y++) {
            for (int z = 0; z < 4; z++) {
                for (int x = 0; x < 4; x++) {
                    compact.set(x, y, z, s.getBiome(x * 4 + 2, y * 4 + 2, z * 4 + 2));
                }
            }
        }
        return compact.pack(factory.noiseBiomeStrategy());
    }
}
