package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.platform.NativeImage;
import dev.minecraftue.bridge.UploadedSprite;
import net.minecraft.client.renderer.texture.SpriteContents;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SpriteContents.class)
abstract class SpriteUploadMixin implements UploadedSprite {
    @Unique private Frame minecraftUe$frame;

    @Inject(method = "upload", at = @At("RETURN"))
    private void minecraftUe$record(int x, int y, int frameX, int frameY, NativeImage[] images, CallbackInfo ci) {
        if (((SpriteContents) (Object) this).getFrameCount() > 1) {
            minecraftUe$frame = new Frame(frameX, frameY, images);
        }
    }

    @Override public Frame minecraftUe$uploadedFrame() { return minecraftUe$frame; }
}
