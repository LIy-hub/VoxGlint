package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import dev.minecraftue.bridge.mixin.SidecarMetadataAccessor;
import dev.minecraftue.bridge.mixin.SpriteContentsAccessor;
import net.minecraft.client.renderer.texture.MipmapStrategy;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.metadata.MetadataSectionType;

import java.util.List;

/** Supply the runtime Mixin accessors in the headless contract. */
final class TestSidecar extends SpriteContents implements SpriteContentsAccessor, SidecarMetadataAccessor {
    private final NativeImage image;
    int closes;

    TestSidecar(Identifier name, FrameSize size, NativeImage image) {
        super(name, size, image);
        this.image = image;
    }

    @Override public NativeImage[] minecraftUe$getMipImages() { return new NativeImage[] {image}; }
    @Override public List<MetadataSectionType.WithValue<?>> minecraftUe$additionalMetadata() { return List.of(); }
    @Override public MipmapStrategy minecraftUe$mipmapStrategy() { return MipmapStrategy.AUTO; }
    @Override public float minecraftUe$alphaCutoffBias() { return 0.0f; }
    @Override public void close() { closes++; super.close(); }
}
