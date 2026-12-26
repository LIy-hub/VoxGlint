package dev.minecraftue.bridge.mixin;

import net.minecraft.client.renderer.rendertype.LayeringTransform;
import net.minecraft.client.renderer.rendertype.RenderSetup;
import net.minecraft.client.renderer.rendertype.TextureTransform;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

import java.util.Map;

@Mixin(RenderSetup.class)
public interface DynamicRenderSetupAccessor {
    @Accessor("textures")
    Map<String, ?> minecraftUe$getTextures();

    @Accessor("layeringTransform")
    LayeringTransform minecraftUe$getLayeringTransform();

    @Accessor("textureTransform")
    TextureTransform minecraftUe$getTextureTransform();
}
