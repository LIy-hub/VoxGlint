package dev.minecraftue.bridge;

import net.minecraft.resources.ResourceLocation;

final class McResources {
    private McResources() {}

    static ResourceLocation vanilla(String path) { return new ResourceLocation("minecraft", path); }
    static ResourceLocation parse(String key) { return new ResourceLocation(key); }
    static ResourceLocation id(String namespace, String path) { return new ResourceLocation(namespace, path); }
}
