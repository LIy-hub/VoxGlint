package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ServerData;
import net.minecraft.resources.ResourceKey;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.chunk.storage.RegionFile;
import net.minecraft.world.level.chunk.storage.RegionFileVersion;
import net.minecraft.world.level.chunk.storage.RegionStorageInfo;

import java.io.IOException;
import java.nio.file.Path;

/** Per-session storage identity used by the remote terrain cache. */
record McRegionFiles(RegionStorageInfo info) {
    McRegionFiles(String world, ResourceKey<Level> dimension) {
        this(new RegionStorageInfo(world, dimension, "chunk"));
    }

    static String serverType(ServerData server) { return server.type().name(); }

    RegionFile open(Path file, Path directory, RegionFileVersion compression) throws IOException {
        return new RegionFile(info, file, directory, compression, false);
    }
}
