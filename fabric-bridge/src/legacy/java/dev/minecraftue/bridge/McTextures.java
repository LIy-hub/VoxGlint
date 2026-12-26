package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.AbstractTexture;
import net.minecraft.client.renderer.texture.DynamicTexture;
import net.minecraft.client.renderer.texture.MissingTextureAtlasSprite;
import net.minecraft.client.renderer.texture.SimpleTexture;
import net.minecraft.resources.Identifier;
import org.lwjgl.system.MemoryUtil;

import java.io.IOException;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;

import static org.lwjgl.opengl.GL32C.*;

final class McTextures {
    private McTextures() {}
    static LegacyTexture gpu(AbstractTexture source) {
        return ((LegacyTexture.Owner) source).minecraftUe$texture();
    }
    static boolean missing(Minecraft mc, Identifier location, AbstractTexture texture) {
        if (location.equals(MissingTextureAtlasSprite.getLocation())) return false;
        return texture == MissingTextureAtlasSprite.getTexture() || texture.getClass() == SimpleTexture.class
                && mc.getResourceManager().getResource(location).isEmpty();
    }
    static boolean canExport(AbstractTexture source, LegacyTexture gpu) {
        return gpu.width() > 0 && gpu.height() > 0;
    }
    static boolean reloadable(AbstractTexture source, LegacyTexture gpu) {
        return source.getClass() == SimpleTexture.class;
    }
    record Contents(NativeImage image) implements AutoCloseable {
        public void close() { image.close(); }
    }
    static Contents load(Minecraft mc, Identifier location, AbstractTexture texture) throws IOException {
        try (var stream = mc.getResourceManager().open(location)) {
            return new Contents(NativeImage.read(stream));
        }
    }
    static int[] abgr(NativeImage image) { return image.getPixelsRGBA(); }
    static boolean grayscale(LegacyTexture gpu) { return gpu.grayscale(); }
    static boolean canReadback(LegacyTexture gpu) { return glIsTexture(gpu.id()); }

    static void read(LegacyTexture gpu, int mip, int bytes, BooleanSupplier cancelled,
                     Consumer<byte[]> complete, Consumer<RuntimeException> error) {
        // Static resources and DynamicTexture use their CPU image. This path covers GL-only skins and glyph sheets.
        int texture = glGetInteger(GL_TEXTURE_BINDING_2D);
        int buffer = glGetInteger(GL_PIXEL_PACK_BUFFER_BINDING);
        int alignment = glGetInteger(GL_PACK_ALIGNMENT);
        int stride = glGetInteger(GL_PACK_ROW_LENGTH);
        int row = glGetInteger(GL_PACK_SKIP_ROWS);
        int pixel = glGetInteger(GL_PACK_SKIP_PIXELS);
        var data = MemoryUtil.memAlloc(bytes);
        try {
            glBindTexture(GL_TEXTURE_2D, gpu.id());
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glPixelStorei(GL_PACK_ROW_LENGTH, 0);
            glPixelStorei(GL_PACK_SKIP_ROWS, 0);
            glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
            if (glGetTexLevelParameteri(GL_TEXTURE_2D, mip, GL_TEXTURE_WIDTH) != gpu.getWidth(mip)
                    || glGetTexLevelParameteri(GL_TEXTURE_2D, mip, GL_TEXTURE_HEIGHT) != gpu.getHeight(mip)) {
                throw new IllegalStateException("Dynamic GL texture resized during readback");
            }
            glGetTexImage(GL_TEXTURE_2D, mip, gpu.grayscale() ? GL_RED : GL_RGBA, GL_UNSIGNED_BYTE, data);
            byte[] pixels = new byte[bytes];
            data.get(pixels);
            if (!cancelled.getAsBoolean()) complete.accept(pixels);
        } catch (RuntimeException failure) {
            if (!cancelled.getAsBoolean()) error.accept(failure);
        } finally {
            MemoryUtil.memFree(data);
            glPixelStorei(GL_PACK_ALIGNMENT, alignment);
            glPixelStorei(GL_PACK_ROW_LENGTH, stride);
            glPixelStorei(GL_PACK_SKIP_ROWS, row);
            glPixelStorei(GL_PACK_SKIP_PIXELS, pixel);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
            glBindTexture(GL_TEXTURE_2D, texture);
        }
    }
}
