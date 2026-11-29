package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.texture.MipmapStrategy;
import net.minecraft.client.renderer.texture.ReloadableTexture;
import net.minecraft.client.renderer.texture.TextureContents;
import net.minecraft.client.resources.metadata.texture.TextureMetadataSection;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.ResourceManager;
import net.minecraft.util.ARGB;

import java.io.FileNotFoundException;
import java.io.IOException;

public final class VoxGlintWordmark {
    private static final Identifier TEXTURE = Identifier.fromNamespaceAndPath(
            "minecraft_ue_bridge", "textures/gui/voxglint_wordmark.png");
    private static final int TEXTURE_WIDTH = 3584;
    private static final int TEXTURE_HEIGHT = 512;
    // Visible width inside the texture's transparent margins.
    private static final int INK_WIDTH = 3100;
    private static boolean loaded;

    private VoxGlintWordmark() {}

    static void load() {
        if (loaded) {
            return;
        }
        Minecraft.getInstance().getTextureManager().registerAndLoad(TEXTURE, new ReloadableTexture(TEXTURE) {
            @Override
            public TextureContents loadContents(ResourceManager resources) throws IOException {
                if (resources.getResource(TEXTURE).isPresent()) {
                    return TextureContents.load(resources, TEXTURE);
                }
                try (var stream = VoxGlintWordmark.class.getResourceAsStream(
                        "/assets/" + TEXTURE.getNamespace() + "/" + TEXTURE.getPath())) {
                    if (stream == null) {
                        throw new FileNotFoundException(TEXTURE.toString());
                    }
                    return new TextureContents(NativeImage.read(stream), new TextureMetadataSection(true, true, MipmapStrategy.AUTO, 0.0f));
                }
            }
        });
        loaded = true;
    }

    static void release() {
        Minecraft.getInstance().getTextureManager().release(TEXTURE);
        loaded = false;
    }

    static int imageHeight(int inkWidth) {
        int width = Math.round(inkWidth * (float) TEXTURE_WIDTH / INK_WIDTH);
        return Math.round(width * (float) TEXTURE_HEIGHT / TEXTURE_WIDTH);
    }

    public static void extract(GuiGraphicsExtractor graphics, int screenWidth, float centerY, int inkWidth, float alpha) {
        load();
        int width = Math.round(inkWidth * (float) TEXTURE_WIDTH / INK_WIDTH);
        int height = imageHeight(inkWidth);
        int y = Math.round(centerY - height / 2.0f);
        graphics.blit(RenderPipelines.GUI_TEXTURED, TEXTURE, (screenWidth - width) / 2, y, 0, 0,
                width, height, TEXTURE_WIDTH, TEXTURE_HEIGHT, TEXTURE_WIDTH, TEXTURE_HEIGHT, ARGB.white(alpha));
    }
}
