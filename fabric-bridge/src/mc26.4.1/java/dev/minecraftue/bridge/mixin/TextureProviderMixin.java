package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.TextureOrigin;
import net.minecraft.client.renderer.texture.TextureProvider2d;
import net.minecraft.client.renderer.texture.TextureResources;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(TextureProvider2d.class)
abstract class TextureProviderMixin {
    @Inject(method = "createTexture(Lnet/minecraft/client/renderer/texture/TextureContents;Lnet/minecraft/resources/Identifier;)Lnet/minecraft/client/renderer/texture/TextureResources;",
            at = @At("RETURN"))
    private void minecraftUe$bindProvider(CallbackInfoReturnable<TextureResources> cir) {
        ((TextureOrigin) (Object) cir.getReturnValue()).minecraftUe$setProvider((TextureProvider2d) (Object) this);
    }
}
