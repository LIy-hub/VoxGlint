package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.server.packs.resources.ResourceMetadata;

final class SectionLightingContract extends LegacySectionLighting {
    public static void main(String[] args) {
        checkLighting(() -> new SpriteContents(McResources.vanilla("block/sea_lantern"),
                new FrameSize(16, 16), new NativeImage(16, 16, true), ResourceMetadata.EMPTY));
    }
}
