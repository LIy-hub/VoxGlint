package dev.minecraftue.api;

public interface VoxGlintTranslator {
    String id();
    ApiRange supportedApi();
    void register(VoxGlintRegistrar registrar);
}
