package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import dev.minecraftue.bridge.mixin.SpriteContentsAccessor;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.resources.metadata.animation.AnimationMetadataSection;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.resources.ResourceLocation;

final class TestSidecar extends SpriteContents implements SpriteContentsAccessor {
    private final NativeImage image;
    int closes;

    TestSidecar(ResourceLocation name, FrameSize size, NativeImage image) {
        super(name, size, image, AnimationMetadataSection.EMPTY);
        this.image = image;
    }

    @Override public NativeImage[] minecraftUe$getMipImages() { return new NativeImage[] {image}; }
    @Override public void close() { closes++; super.close(); }
}
