package dev.minecraftue.bridge.mixin;

import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.minecraftue.bridge.TextureOrigin;
import net.minecraft.client.renderer.texture.TextureResources;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.ModifyArg;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = "net.minecraft.client.resources.MapTextureManager$MapInstance")
abstract class MapTextureMixin {
    @Shadow @Final private TextureResources textureResources;

    @ModifyArg(method = "<init>", index = 1,
            at = @At(value = "INVOKE", target = "Lcom/mojang/renderpearl/api/device/GpuDevice;createTexture(Ljava/util/function/Supplier;ILcom/mojang/renderpearl/api/GpuFormat;IIII)Lcom/mojang/renderpearl/api/textures/GpuTexture;"))
    private int minecraftUe$allowReadback(int usage) {
        return usage | GpuTexture.USAGE_COPY_SRC;
    }

    @Inject(method = "updateTextureIfNeeded", at = @At(value = "INVOKE", shift = At.Shift.AFTER,
            target = "Lcom/mojang/blaze3d/platform/NativeImage;writeToGpuTexture(Lcom/mojang/renderpearl/api/commands/CommandEncoder;Lcom/mojang/renderpearl/api/textures/GpuTexture;)V"))
    private void minecraftUe$mapUpdated(CallbackInfo ci) {
        ((TextureOrigin) (Object) textureResources).minecraftUe$uploaded();
    }
}
