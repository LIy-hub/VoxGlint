package dev.minecraftue.bridge.mixin;

import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Invoker;

@Mixin(targets = "com.mojang.renderpearl.backend.opengl.GlTexture")
public interface GlTextureAccess {
    @Invoker("glId")
    int minecraftUe$glId();
}
