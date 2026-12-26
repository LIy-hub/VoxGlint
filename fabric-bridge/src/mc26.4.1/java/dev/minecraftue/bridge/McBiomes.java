package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.world.level.chunk.ChunkAccess;

final class McBiomes {
    private McBiomes() {}

    static String worldKey(ClientLevel level) {
        // Login no longer carries a biome zoom seed. Keep this server's block-biome
        // cache separate from the old seed-based worlds and distinguish dimension types.
        return RemoteChunkCache.serverKey(level.dimensionTypeRegistration().unwrapKey().orElseThrow()
                .identifier().toString(), "block-biomes");
    }

    static PrecipitationGridStream.BiomeAt precipitation(ClientLevel level) {
        // The client now receives resolved 16^3 biomes. No neighboring chunk or second zoom is needed.
        return ChunkAccess::getBiome;
    }
}
