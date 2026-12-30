package dev.minecraftue.bridge.mixin;

import net.minecraft.client.renderer.texture.SpriteContents;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(SpriteContents.AnimationState.class)
public interface AnimationFrameAccessor {
    @Accessor("frame")
    int minecraftUe$frame();
}
