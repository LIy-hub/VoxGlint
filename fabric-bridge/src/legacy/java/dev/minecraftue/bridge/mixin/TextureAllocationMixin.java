package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.LegacyTexture;
import net.minecraft.client.renderer.texture.AbstractTexture;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(AbstractTexture.class)
abstract class TextureAllocationMixin implements LegacyTexture.Owner {
    @Shadow protected int id;
    @Unique private LegacyTexture minecraftUe$allocation;

    @Override public LegacyTexture minecraftUe$texture() {
        if (minecraftUe$allocation == null || minecraftUe$allocation.id() != id) {
            minecraftUe$allocation = LegacyTexture.open(id);
        }
        return minecraftUe$allocation;
    }

    @Inject(method = "releaseId", at = @At("HEAD"))
    private void minecraftUe$release(CallbackInfo ci) {
        if (minecraftUe$allocation != null) minecraftUe$allocation.invalidate();
        minecraftUe$allocation = null;
    }
}
