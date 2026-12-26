package dev.minecraftue.bridge;

import net.minecraft.client.renderer.block.model.BakedQuad;

@FunctionalInterface
public interface QuadOutput {
    void put(float x, float y, float z, BakedQuad quad, QuadLighting light);
}
