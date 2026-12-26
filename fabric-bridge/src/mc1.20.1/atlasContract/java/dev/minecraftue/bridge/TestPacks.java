package dev.minecraftue.bridge;

import net.minecraft.server.packs.PathPackResources;
import net.minecraft.server.packs.repository.PackRepository;
import net.minecraft.server.packs.repository.ServerPacksSource;

import java.nio.file.Path;

final class TestPacks {
    static PackRepository vanilla() { return new PackRepository(new ServerPacksSource()); }

    static PathPackResources open(String name, Path root) {
        return new PathPackResources(name, root, false);
    }
}
