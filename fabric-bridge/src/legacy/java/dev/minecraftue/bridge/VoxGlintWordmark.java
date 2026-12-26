package dev.minecraftue.bridge;

import com.mojang.blaze3d.systems.RenderSystem;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.SimpleTexture;
import net.minecraft.client.resources.metadata.texture.TextureMetadataSection;
import net.minecraft.server.packs.resources.ResourceManager;

import java.io.IOException;

import static dev.minecraftue.bridge.WordmarkAsset.*;

public final class VoxGlintWordmark {
    private static boolean loaded;

    private VoxGlintWordmark() {}

    static void load() {
        if (loaded) return;
        Minecraft.getInstance().getTextureManager().register(TEXTURE, new SimpleTexture(TEXTURE) {
            @Override
            protected TextureImage getTextureImage(ResourceManager resources) {
                if (resources.getResource(TEXTURE).isPresent()) return super.getTextureImage(resources);
                try {
                    return new TextureImage(new TextureMetadataSection(true, true), WordmarkAsset.readBundled());
                } catch (IOException failure) {
                    return new TextureImage(failure);
                }
            }
        });
        loaded = true;
    }

    static void release() {
        Minecraft.getInstance().getTextureManager().release(TEXTURE);
        loaded = false;
    }

    static int imageHeight(int inkWidth) { return WordmarkAsset.imageHeight(inkWidth); }

    public static void extract(LegacyGraphics graphics, int screenWidth, float centerY, int inkWidth, float alpha) {
        load();
        int width = imageWidth(inkWidth);
        int height = imageHeight(inkWidth);
        int y = Math.round(centerY - height / 2.0f);
        graphics.raw().flush();
        RenderSystem.enableBlend();
        RenderSystem.defaultBlendFunc();
        RenderSystem.setShaderColor(1, 1, 1, alpha);
        try {
            graphics.raw().blit(TEXTURE, (screenWidth - width) / 2, y, width, height,
                    0, 0, TEXTURE_WIDTH, TEXTURE_HEIGHT, TEXTURE_WIDTH, TEXTURE_HEIGHT);
        } finally {
            RenderSystem.setShaderColor(1, 1, 1, 1);
            RenderSystem.disableBlend();
        }
    }
}
