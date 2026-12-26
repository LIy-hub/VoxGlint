package dev.minecraftue.bridge;

import dev.minecraftue.bridge.mixin.BiomeManagerAccessor;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.QuartPos;

import java.util.HexFormat;

final class McBiomes {
    private McBiomes() {}

    static String worldKey(ClientLevel level) {
        long seed = ((BiomeManagerAccessor) level.getBiomeManager()).minecraftUe$getBiomeZoomSeed();
        return HexFormat.of().toHexDigits(seed);
    }

    static PrecipitationGridStream.BiomeAt precipitation(ClientLevel level) {
        var chunks = level.getChunkSource();
        var manager = level.getBiomeManager().withDifferentSource((x, y, z) -> {
            var source = McChunks.loaded(chunks, QuartPos.toSection(x), QuartPos.toSection(z));
            // Do not replace a missing neighbor with plains during interpolation.
            return source == null ? null : source.getNoiseBiome(x, y, z);
        });
        return (chunk, pos) -> manager.getBiome(pos);
    }
}
