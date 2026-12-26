package dev.minecraftue.api;

/** Compile-time entry point for optional VoxGlint integrations. */
public final class VoxGlintApi {
    public static final int API_VERSION = 1;
    public static final String ENTRYPOINT_KEY = "voxglint";

    private VoxGlintApi() {}

    public record Capabilities(boolean apiLights, boolean extendedDynamicLimits,
                               boolean dynamicRenderStates, boolean extendedAtlas) {
        public int maxWorldVertices() { return extendedDynamicLimits ? 131072 : 32768; }
        public int maxWorldInstances() { return extendedDynamicLimits ? 2048 : 512; }
        public float maxScale() { return extendedDynamicLimits ? 64 : 16; }
    }
}
