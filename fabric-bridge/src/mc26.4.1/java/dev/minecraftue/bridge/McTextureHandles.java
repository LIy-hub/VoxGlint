package dev.minecraftue.bridge;

import com.mojang.renderpearl.api.textures.GpuTexture;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureContents;
import net.minecraft.client.renderer.texture.TextureHandle;
import net.minecraft.client.renderer.texture.TextureProvider2d;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.ResourceManager;

import java.io.IOException;

final class McTextureHandles {
    private McTextureHandles() {}

    static GpuTexture atlas(TextureAtlas atlas) { return atlas.getTexture().texture(); }

    static GpuTexture gpu(TextureHandle source) { return source.textureView().texture(); }

    static boolean missing(Minecraft client, Identifier location, TextureHandle source) {
        return source instanceof TextureOrigin origin && origin.minecraftUe$provider() == TextureProvider2d.INSTANCE
                && !location.equals(McScene.intentionalMissing())
                && client.getResourceManager().getResource(location).isEmpty();
    }

    static boolean canExport(TextureHandle source, GpuTexture gpu) {
        return McTextureSource.atlasOf(source) != null || reloadable(source, gpu) || McTextures.canReadback(gpu);
    }

    static boolean reloadable(TextureHandle source, GpuTexture gpu) {
        return source instanceof TextureOrigin origin && origin.minecraftUe$provider() != null
                && gpu.getDepthOrLayers() == 1;
    }

    static TextureContents load(Minecraft client, Identifier location, TextureHandle source) throws IOException {
        return ((TextureOrigin) source).minecraftUe$provider().prepareState(client.getResourceManager(), location);
    }

    static void registerWordmark(Identifier location) {
        Minecraft.getInstance().getTextureManager().registerProvider(location, new TextureProvider2d() {
            @Override
            public TextureContents prepareState(ResourceManager resources, Identifier id) throws IOException {
                return VoxGlintWordmark.contents(resources);
            }
        });
    }
}
