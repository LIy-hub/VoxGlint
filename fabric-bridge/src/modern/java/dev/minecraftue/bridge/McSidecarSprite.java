package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import dev.minecraftue.bridge.mixin.SidecarMetadataAccessor;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.client.resources.metadata.texture.TextureMetadataSection;

import java.util.Optional;

final class McSidecarSprite {
    private McSidecarSprite() {}

    static boolean animated(SpriteContents sprite) { return sprite.isAnimated(); }

    static SpriteContents copy(SpriteContents sprite, FrameSize size, NativeImage image) {
        var metadata = (SidecarMetadataAccessor) sprite;
        var filtering = new TextureMetadataSection(false, false,
                metadata.minecraftUe$mipmapStrategy(), metadata.minecraftUe$alphaCutoffBias());
        return new SpriteContents(sprite.name(), size, image, Optional.empty(),
                metadata.minecraftUe$additionalMetadata(), Optional.of(filtering));
    }
}
