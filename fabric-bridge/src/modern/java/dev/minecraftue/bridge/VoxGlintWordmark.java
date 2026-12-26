package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.texture.MipmapStrategy;
import net.minecraft.client.renderer.texture.TextureContents;
import net.minecraft.client.resources.metadata.texture.TextureMetadataSection;
import net.minecraft.server.packs.resources.ResourceManager;
import net.minecraft.util.ARGB;

import java.io.IOException;

import static dev.minecraftue.bridge.WordmarkAsset.*;

public final class VoxGlintWordmark {
    private static boolean loaded;

    private VoxGlintWordmark() {}

    static void load() {
        if (loaded) {
            return;
        }
        McTextureHandles.registerWordmark(TEXTURE);
        loaded = true;
    }

    static TextureContents contents(ResourceManager resources) throws IOException {
        if (resources.getResource(TEXTURE).isPresent()) {
            return TextureContents.load(resources, TEXTURE);
        }
        return new TextureContents(WordmarkAsset.readBundled(),
                new TextureMetadataSection(true, true, MipmapStrategy.AUTO, 0.0f));
    }

    static void release() {
        Minecraft.getInstance().getTextureManager().release(TEXTURE);
        loaded = false;
    }

    static int imageHeight(int inkWidth) { return WordmarkAsset.imageHeight(inkWidth); }

    public static void extract(GuiGraphicsExtractor graphics, int screenWidth, float centerY, int inkWidth, float alpha) {
        load();
        int width = imageWidth(inkWidth);
        int height = imageHeight(inkWidth);
        int y = Math.round(centerY - height / 2.0f);
        graphics.blit(RenderPipelines.GUI_TEXTURED, TEXTURE, (screenWidth - width) / 2, y, 0, 0,
                width, height, TEXTURE_WIDTH, TEXTURE_HEIGHT, TEXTURE_WIDTH, TEXTURE_HEIGHT, ARGB.white(alpha));
    }
}
