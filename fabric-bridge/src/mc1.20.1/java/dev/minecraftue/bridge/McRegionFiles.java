package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ServerData;
import net.minecraft.resources.ResourceKey;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.chunk.storage.RegionFile;
import net.minecraft.world.level.chunk.storage.RegionFileVersion;

import java.io.IOException;
import java.nio.file.Path;

/** 1.20.1 keeps world identity in the directory and has no RegionStorageInfo parameter. */
record McRegionFiles(String world, ResourceKey<Level> dimension) {
    static String serverType(ServerData server) { return server.isLan() ? "LAN" : "OTHER"; }

    RegionFile open(Path file, Path directory, RegionFileVersion compression) throws IOException {
        return new RegionFile(file, directory, compression, false);
    }
}
