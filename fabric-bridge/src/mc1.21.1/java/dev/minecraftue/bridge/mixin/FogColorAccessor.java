package dev.minecraftue.bridge.mixin;

import net.minecraft.client.renderer.FogRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(FogRenderer.class)
public interface FogColorAccessor {
    @Accessor("fogRed") static float minecraftUe$red() { throw new AssertionError(); }
    @Accessor("fogGreen") static float minecraftUe$green() { throw new AssertionError(); }
    @Accessor("fogBlue") static float minecraftUe$blue() { throw new AssertionError(); }
}
