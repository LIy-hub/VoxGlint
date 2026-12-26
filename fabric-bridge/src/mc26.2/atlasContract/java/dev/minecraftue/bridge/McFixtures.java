package dev.minecraftue.bridge;

import com.mojang.blaze3d.GpuFormat;
import com.mojang.blaze3d.textures.GpuTexture;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.HolderLookup;
import net.minecraft.data.registries.VanillaRegistries;

final class McFixtures {
    static void verifyKeyboard() {
        // GLFW's scancode lookup needs a live window. The v30 modifiers and scroll retain GLFW semantics.
        if (McInput.horizontal(1) != 1 || McInput.modifiers(63) != 63) throw new AssertionError("GLFW input");
    }
    static HolderLookup.Provider worldLookup() { return VanillaRegistries.createLookup(); }
    static int everyTick() { return 1; }
    static BakedQuad.MaterialInfo material(TextureAtlasSprite sprite, ChunkSectionLayer layer, int emission) {
        return new BakedQuad.MaterialInfo(sprite, layer, null, -1, true, emission);
    }
    static final class Handle extends GpuTexture {
        private boolean closed;
        Handle() { super(USAGE_COPY_SRC, "retry fixture", GpuFormat.RGBA8_UNORM, 1, 1, 1, 1); }
        @Override public void close() { closed = true; }
        @Override public boolean isClosed() { return closed; }
    }
}
