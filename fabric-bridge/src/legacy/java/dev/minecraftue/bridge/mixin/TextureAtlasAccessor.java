package dev.minecraftue.bridge.mixin;

import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.resources.Identifier;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

import java.util.Map;

@Mixin(TextureAtlas.class)
public interface TextureAtlasAccessor {
    @Accessor("texturesByName") Map<Identifier, TextureAtlasSprite> minecraftUe$sprites();
    @Accessor("width") int minecraftUe$width();
    @Accessor("height") int minecraftUe$height();
    @Accessor("mipLevel") int minecraftUe$lastMip();
}
