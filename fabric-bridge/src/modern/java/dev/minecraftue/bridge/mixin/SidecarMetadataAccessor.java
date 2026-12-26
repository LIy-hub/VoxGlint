package dev.minecraftue.bridge.mixin;

import net.minecraft.client.renderer.texture.MipmapStrategy;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.server.packs.metadata.MetadataSectionType;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

import java.util.List;

@Mixin(SpriteContents.class)
public interface SidecarMetadataAccessor {
    @Accessor("additionalMetadata")
    List<MetadataSectionType.WithValue<?>> minecraftUe$additionalMetadata();

    @Accessor("mipmapStrategy")
    MipmapStrategy minecraftUe$mipmapStrategy();

    @Accessor("alphaCutoffBias")
    float minecraftUe$alphaCutoffBias();
}
