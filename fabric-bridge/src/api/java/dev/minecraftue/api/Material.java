package dev.minecraftue.api;

import java.util.Objects;

public record Material(TextureSource texture, BlendMode blendMode, EmissionMode emissionMode,
                       boolean castShadow, boolean textSurface, int sortLayer) {
    public Material {
        Objects.requireNonNull(texture);
        Objects.requireNonNull(blendMode);
        Objects.requireNonNull(emissionMode);
        if (sortLayer < 0 || sortLayer > 3) throw new IllegalArgumentException("Sort layer must be 0..3");
    }

    public static Material opaque(TextureSource texture) {
        return new Material(texture, BlendMode.MASKED, EmissionMode.NONE, true, false, 0);
    }

    public sealed interface TextureSource permits White, BlockAtlas, ResourceId, Dynamic {}
    public record White() implements TextureSource {}
    public record BlockAtlas() implements TextureSource {}
    public record ResourceId(String id) implements TextureSource {
        public ResourceId {
            if (!Objects.requireNonNull(id).matches("[a-z0-9_.-]+:[a-z0-9_./-]+")) {
                throw new IllegalArgumentException("Expected namespace:path");
            }
        }
    }
    public record Dynamic(DynamicTexture texture) implements TextureSource {
        public Dynamic { Objects.requireNonNull(texture); }
    }

    public enum BlendMode { MASKED, TRANSLUCENT }
    /** Values are the dynamic mesh wire emission field. */
    public enum EmissionMode {
        NONE(0), LOW(1), MEDIUM(2), HIGH(3), MAX(4), FULLBRIGHT(5), LIGHT_MAX(6);
        private final int wireValue;
        EmissionMode(int wireValue) { this.wireValue = wireValue; }
        public int wireValue() { return wireValue; }
    }
}
