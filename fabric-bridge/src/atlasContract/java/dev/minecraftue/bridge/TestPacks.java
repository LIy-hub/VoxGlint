package dev.minecraftue.bridge;

import net.minecraft.network.chat.Component;
import net.minecraft.server.packs.PackLocationInfo;
import net.minecraft.server.packs.PathPackResources;
import net.minecraft.server.packs.repository.PackRepository;
import net.minecraft.server.packs.repository.ServerPacksSource;
import net.minecraft.server.packs.repository.PackSource;

import java.nio.file.Path;
import java.util.Optional;

final class TestPacks {
    static PackRepository vanilla() { return ServerPacksSource.createVanillaTrustedRepository(); }

    static PathPackResources open(String name, Path root) {
        var location = new PackLocationInfo(name, Component.literal(name), PackSource.DEFAULT, Optional.empty());
        return new PathPackResources(location, root);
    }
}
