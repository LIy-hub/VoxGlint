package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.vertex.SectionBufferBuilder;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(SectionBufferBuilder.class)
public interface BufferBuilderAccessor {
    @Accessor("vertices")
    int minecraftUe$getVertexCount();
}
