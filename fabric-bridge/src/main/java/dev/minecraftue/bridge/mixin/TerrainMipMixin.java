package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.TerrainMipAlignment;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.renderer.texture.SpriteLoader;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.resources.Identifier;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

import java.util.List;
import java.util.concurrent.Executor;

@Mixin(SpriteLoader.class)
abstract class TerrainMipMixin {
    @Shadow @Final private Identifier location;
    @Shadow @Final private int maxSupportedTextureSize;

    @ModifyVariable(method = "stitch", at = @At("HEAD"), argsOnly = true, ordinal = 0)
    private List<SpriteContents> minecraftUe$alignSidecars(List<SpriteContents> sprites,
            List<SpriteContents> original, int mipLevel, Executor executor) {
        return TextureAtlas.LOCATION_BLOCKS.equals(location)
                ? TerrainMipAlignment.align(sprites, mipLevel, maxSupportedTextureSize) : sprites;
    }
}
