package dev.minecraftue.api;

/** Registration is synchronous and closes when the entrypoint's register method returns. */
public interface VoxGlintRegistrar {
    VoxGlintApi.Capabilities capabilities();
    Channel channel();
    void claimEntity(String typeId, int priority, Translator translator);
    void claimBlockEntity(String typeId, int priority, Translator translator);
    void registerWorldTranslator(Translator translator);
    void registerPartHook(PartHook hook);
}
