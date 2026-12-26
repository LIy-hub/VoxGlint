package dev.minecraftue.bridge;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.backend.common.BaseGpuTexture;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.HolderLookup;
import net.minecraft.data.registries.VanillaRegistries;
import net.minecraft.world.entity.UpdateInterval;

import static org.lwjgl.sdl.SDLScancode.*;

final class McFixtures {
    static void verifyKeyboard() {
        int[][] codes = {{0x01, SDL_SCANCODE_ESCAPE}, {0x11, SDL_SCANCODE_W}, {0x12, SDL_SCANCODE_E},
                {0x1e, SDL_SCANCODE_A}, {0x1f, SDL_SCANCODE_S}, {0x20, SDL_SCANCODE_D},
                {0x39, SDL_SCANCODE_SPACE}, {0x3d, SDL_SCANCODE_F3}, {0x11c, SDL_SCANCODE_KP_ENTER},
                {0x11d, SDL_SCANCODE_RCTRL}, {0x148, SDL_SCANCODE_UP}, {0x153, SDL_SCANCODE_DELETE}};
        for (int[] pair : codes) {
            if (McInput.scanCode(pair[0]) != pair[1]) throw new AssertionError("Physical key " + pair[0]);
        }
        if (McInput.key(0, 0) != null || McInput.horizontal(1) != -1) throw new AssertionError("SDL input");
    }
    static HolderLookup.Provider worldLookup() { return VanillaRegistries.createWorldLookup(); }
    static UpdateInterval everyTick() { return UpdateInterval.periodic(1); }
    static BakedQuad.MaterialInfo material(TextureAtlasSprite sprite, ChunkSectionLayer layer, int emission) {
        return new BakedQuad.MaterialInfo(sprite, layer, null, null, null, -1, null, emission);
    }
    static final class Handle extends BaseGpuTexture {
        private boolean closed;
        Handle() { super(USAGE_COPY_SRC, "retry fixture", GpuFormat.RGBA8_UNORM, 1, 1, 1, 1); }
        @Override public void close() { closed = true; }
        @Override public boolean isClosed() { return closed; }
    }
}
