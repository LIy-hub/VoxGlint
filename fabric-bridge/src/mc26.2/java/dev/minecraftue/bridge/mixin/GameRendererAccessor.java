package dev.minecraftue.bridge.mixin;

import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.ScreenEffectRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(GameRenderer.class)
public interface GameRendererAccessor {
    @Accessor("screenEffectRenderer")
    ScreenEffectRenderer minecraftUe$getScreenEffectRenderer();

    @Accessor("effectActive") boolean minecraftUe$effectActive();
    @Accessor("postEffectId") net.minecraft.resources.Identifier minecraftUe$postEffect();
    @Accessor("spinningEffectTime") float minecraftUe$spinningTime();
    @Accessor("spinningEffectSpeed") float minecraftUe$spinningSpeed();
}
