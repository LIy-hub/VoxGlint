package dev.minecraftue.bridge;

import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureProvider2d;

/** Metadata lives on a handle, so releasing or replacing a texture also releases its origin. */
public interface TextureOrigin extends DynamicTextureRevision {
    void minecraftUe$uploaded();
    void minecraftUe$setAtlas(TextureAtlas atlas);
    TextureAtlas minecraftUe$atlas();
    void minecraftUe$setProvider(TextureProvider2d provider);
    TextureProvider2d minecraftUe$provider();
}
