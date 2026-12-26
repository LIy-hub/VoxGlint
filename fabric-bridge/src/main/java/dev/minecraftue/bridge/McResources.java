package dev.minecraftue.bridge;

import net.minecraft.resources.Identifier;

/** All construction of vanilla and namespaced resource keys goes through the selected client's parser. */
final class McResources {
    private McResources() {}

    static Identifier vanilla(String path) { return Identifier.withDefaultNamespace(path); }
    static Identifier parse(String key) { return Identifier.parse(key); }
    static Identifier id(String namespace, String path) { return Identifier.fromNamespaceAndPath(namespace, path); }
}
