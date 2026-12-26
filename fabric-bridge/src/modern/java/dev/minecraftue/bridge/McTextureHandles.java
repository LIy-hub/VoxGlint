package dev.minecraftue.bridge;

import com.mojang.blaze3d.textures.GpuTexture;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.AbstractTexture;
import net.minecraft.client.renderer.texture.DynamicTexture;
import net.minecraft.client.renderer.texture.ReloadableTexture;
import net.minecraft.client.renderer.texture.SimpleTexture;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureContents;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.ResourceManager;

import java.io.IOException;

final class McTextureHandles {
    private McTextureHandles() {}

    static GpuTexture atlas(TextureAtlas atlas) { return atlas.getTexture(); }
    static GpuTexture gpu(AbstractTexture source) { return source.getTexture(); }
    static boolean missing(Minecraft mc, Identifier location, AbstractTexture texture) {
        return texture instanceof SimpleTexture simple && !location.equals(McScene.intentionalMissing())
                && mc.getResourceManager().getResource(simple.resourceId()).isEmpty();
    }
    static boolean canExport(AbstractTexture source, GpuTexture gpu) {
        return source instanceof TextureAtlas || source instanceof DynamicTexture dynamic && dynamic.getPixels() != null
                || reloadable(source, gpu) || McTextures.canReadback(gpu);
    }
    static boolean reloadable(AbstractTexture source, GpuTexture gpu) {
        return source instanceof ReloadableTexture && gpu.getDepthOrLayers() == 1;
    }
    static TextureContents load(Minecraft mc, Identifier location, AbstractTexture texture) throws IOException {
        return ((ReloadableTexture) texture).loadContents(mc.getResourceManager());
    }

    static void registerWordmark(Identifier location) {
        Minecraft.getInstance().getTextureManager().registerAndLoad(location, new ReloadableTexture(location) {
            @Override
            public TextureContents loadContents(ResourceManager resources) throws IOException {
                return VoxGlintWordmark.contents(resources);
            }
        });
    }
}
