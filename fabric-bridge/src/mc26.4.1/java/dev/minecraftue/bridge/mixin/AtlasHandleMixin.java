package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.TextureOrigin;
import net.minecraft.client.renderer.texture.TextureAtlas;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(TextureAtlas.class)
abstract class AtlasHandleMixin {
    @Inject(method = "createTexture", at = @At("RETURN"))
    private void minecraftUe$bindAtlas(CallbackInfo ci) {
        TextureAtlas atlas = (TextureAtlas) (Object) this;
        ((TextureOrigin) (Object) atlas.getTexture()).minecraftUe$setAtlas(atlas);
    }
}
