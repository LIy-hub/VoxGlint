package dev.minecraftue.bridge.mixin;

import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.minecraftue.bridge.TextureOrigin;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureProvider2d;
import net.minecraft.client.renderer.texture.TextureResources;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyArg;

@Mixin(TextureResources.class)
abstract class DynamicTextureMixin implements TextureOrigin {
    @Unique private int minecraftUe$revision;
    @Unique private TextureAtlas minecraftUe$atlas;
    @Unique private TextureProvider2d minecraftUe$provider;

    // Skin and other external providers can discard their NativeImage immediately after upload.
    @ModifyArg(method = "from2dImage(Ljava/util/function/Supplier;Lcom/mojang/blaze3d/platform/NativeImage;Lcom/mojang/renderpearl/api/textures/GpuSampler;)Lnet/minecraft/client/renderer/texture/TextureResources;", index = 1,
            at = @At(value = "INVOKE", target = "Lcom/mojang/renderpearl/api/device/GpuDevice;createTexture(Ljava/util/function/Supplier;ILcom/mojang/renderpearl/api/GpuFormat;IIII)Lcom/mojang/renderpearl/api/textures/GpuTexture;"))
    private static int minecraftUe$allowReadback(int usage) {
        return usage | GpuTexture.USAGE_COPY_SRC;
    }

    @Override public void minecraftUe$uploaded() { minecraftUe$revision++; }
    @Override public int minecraftUe$textureRevision() { return minecraftUe$revision; }
    @Override public void minecraftUe$setAtlas(TextureAtlas atlas) { minecraftUe$atlas = atlas; }
    @Override public TextureAtlas minecraftUe$atlas() { return minecraftUe$atlas; }
    @Override public void minecraftUe$setProvider(TextureProvider2d provider) { minecraftUe$provider = provider; }
    @Override public TextureProvider2d minecraftUe$provider() { return minecraftUe$provider; }
}
