package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.resources.metadata.animation.AnimationMetadataSection;
import net.minecraft.client.resources.metadata.animation.FrameSize;

final class McSidecarSprite {
    private McSidecarSprite() {}

    static boolean animated(SpriteContents sprite) { return sprite.getFrameCount() > 1; }

    static SpriteContents copy(SpriteContents sprite, FrameSize size, NativeImage image) {
        return new SpriteContents(sprite.name(), size, image, AnimationMetadataSection.EMPTY);
    }
}
