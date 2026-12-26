package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.client.renderer.texture.AbstractTexture;
import net.minecraft.client.renderer.texture.DynamicTexture;
import net.minecraft.client.renderer.texture.TextureAtlas;

/** Inspect only at upload time. Dynamic textures can replace their CPU pixels between frames. */
record McTextureSource(TextureAtlas atlas, NativeImage pixels) {
    static TextureAtlas atlasOf(AbstractTexture source) {
        return source instanceof TextureAtlas atlas ? atlas : null;
    }

    static McTextureSource inspect(AbstractTexture source) {
        return new McTextureSource(atlasOf(source), source instanceof DynamicTexture t ? t.getPixels() : null);
    }
}
