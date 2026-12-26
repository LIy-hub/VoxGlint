package dev.minecraftue.bridge;

import static org.lwjgl.opengl.GL32C.*;

/** One instance per allocation. GL may recycle the integer name after a resource reload. */
public final class LegacyTexture {
    private final int id, width, height;
    private final boolean grayscale;
    private volatile boolean closed;

    LegacyTexture(int id, int width, int height, boolean grayscale) {
        this.id = id;
        this.width = width;
        this.height = height;
        this.grayscale = grayscale;
    }

    public int id() { return id; }
    int width() { return width; }
    int height() { return height; }
    boolean grayscale() { return grayscale; }
    public void invalidate() { closed = true; }

    public interface Owner { LegacyTexture minecraftUe$texture(); }

    public static LegacyTexture open(int id) {
        if (id <= 0 || !glIsTexture(id)) return null;
        int previous = glGetInteger(GL_TEXTURE_BINDING_2D);
        try {
            glBindTexture(GL_TEXTURE_2D, id);
            int w = glGetTexLevelParameteri(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH);
            int h = glGetTexLevelParameteri(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT);
            int format = glGetTexLevelParameteri(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT);
            if (w <= 0 || h <= 0) return null;
            return new LegacyTexture(id, w, h, format == GL_R8 || format == GL_RED);
        } finally {
            glBindTexture(GL_TEXTURE_2D, previous);
        }
    }
    int getWidth(int level) { return Math.max(1, width >> level); }
    int getHeight(int level) { return Math.max(1, height >> level); }
    // Dynamic GL textures may only allocate level zero. Downsample in the shared pixel writer.
    int getMipLevels() { return 1; }
    boolean isClosed() { return closed; }
}
