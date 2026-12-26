package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.resources.Identifier;

import java.io.FileNotFoundException;
import java.io.IOException;

/** The game may only expose vanilla resources on a Loader-only installation. */
final class WordmarkAsset {
    private static final String NAMESPACE = "minecraft_ue_bridge";
    private static final String PATH = "textures/gui/voxglint_wordmark.png";
    static final String BUNDLED = "assets/" + NAMESPACE + "/" + PATH;
    static final Identifier TEXTURE = McResources.id(NAMESPACE, PATH);
    static final int TEXTURE_WIDTH = 3584;
    static final int TEXTURE_HEIGHT = 512;
    // Visible width inside the texture's transparent margins.
    private static final int INK_WIDTH = 3100;

    private WordmarkAsset() {}

    static int imageWidth(int inkWidth) {
        return Math.round(inkWidth * (float) TEXTURE_WIDTH / INK_WIDTH);
    }

    static int imageHeight(int inkWidth) {
        return Math.round(imageWidth(inkWidth) * (float) TEXTURE_HEIGHT / TEXTURE_WIDTH);
    }

    static NativeImage readBundled() throws IOException {
        try (var input = WordmarkAsset.class.getResourceAsStream("/" + BUNDLED)) {
            if (input == null) throw new FileNotFoundException(BUNDLED);
            return NativeImage.read(input);
        }
    }
}
