package dev.minecraftue.bridge.mixin;

import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.world.item.ItemStack;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(GameRenderer.class)
public interface GameRendererAccessor {
    @Accessor("effectActive") boolean minecraftUe$effectActive();
    @Accessor("confusionAnimationTick") int minecraftUe$animationTick();
    @Accessor("itemActivationTicks") int minecraftUe$activationTicks();
    @Accessor("itemActivationItem") ItemStack minecraftUe$activationItem();
}
