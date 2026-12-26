package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureHandle;

record McTextureSource(TextureAtlas atlas, NativeImage pixels) {
    static TextureAtlas atlasOf(TextureHandle source) {
        return source instanceof TextureOrigin origin ? origin.minecraftUe$atlas() : null;
    }

    static McTextureSource inspect(TextureHandle source) {
        // 26.4 disposes temporary pixels on upload. Use a provider or fenced readback.
        return new McTextureSource(atlasOf(source), null);
    }
}
