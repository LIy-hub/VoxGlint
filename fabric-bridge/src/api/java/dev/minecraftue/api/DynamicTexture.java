package dev.minecraftue.api;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Objects;

/** CPU-owned BGRA texture. Writes can run on worker threads. */
public final class DynamicTexture {
    public record Rect(int x, int y, int width, int height) {}

    private final int width;
    private final int height;
    private final byte[] bgra;
    private final List<Rect> dirty = new ArrayList<>();
    private boolean fullDirty = true;

    public DynamicTexture(int width, int height) {
        if (width < 1 || height < 1 || width > 16384 || height > 16384
                || (long) width * height > 64L * 1024 * 1024) {
            throw new IllegalArgumentException("Invalid dynamic texture dimensions");
        }
        this.width = width;
        this.height = height;
        bgra = new byte[width * height * 4];
    }

    public int width() { return width; }
    public int height() { return height; }

    public synchronized void writeArgbRect(int x, int y, int w, int h, int[] argb) {
        checkRect(x, y, w, h);
        if (Objects.requireNonNull(argb).length != w * h) throw new IllegalArgumentException("Incorrect ARGB pixel count");
        for (int row = 0; row < h; row++) {
            int offset = ((y + row) * width + x) * 4;
            for (int col = 0; col < w; col++, offset += 4) put(offset, argb[row * w + col]);
        }
        if (fullDirty) return;
        Rect region = new Rect(x, y, w, h);
        // Bound memory even if the producer overwrites the same small area between every render turn.
        for (int i = 0; i < dirty.size();) {
            Rect old = dirty.get(i);
            int right = Math.max(old.x + old.width, region.x + region.width);
            int bottom = Math.max(old.y + old.height, region.y + region.height);
            int left = Math.min(old.x, region.x), top = Math.min(old.y, region.y);
            if (right - left <= old.width + region.width && bottom - top <= old.height + region.height) {
                region = new Rect(left, top, right - left, bottom - top);
                dirty.remove(i);
                i = 0;
            } else {
                i++;
            }
        }
        dirty.add(region);
        if (dirty.size() > 16) markFull();
    }

    public synchronized void clear(int argb) {
        if (argb == 0) Arrays.fill(bgra, (byte) 0);
        else for (int i = 0; i < bgra.length; i += 4) put(i, argb);
        markFull();
    }

    private void markFull() {
        dirty.clear();
        fullDirty = true;
    }

    private void put(int offset, int argb) {
        bgra[offset] = (byte) argb;
        bgra[offset + 1] = (byte) (argb >>> 8);
        bgra[offset + 2] = (byte) (argb >>> 16);
        bgra[offset + 3] = (byte) (argb >>> 24);
    }

    /** Host-side transport cursor. The texture has one consuming channel. */
    public synchronized List<Rect> takeDirtyRects() {
        List<Rect> out = fullDirty ? List.of(new Rect(0, 0, width, height)) : List.copyOf(dirty);
        dirty.clear();
        fullDirty = false;
        return out;
    }

    /** Copies tightly packed BGRA without exposing mutable storage. */
    public synchronized void copyBgra(Rect rect, ByteBuffer target) {
        checkRect(rect.x, rect.y, rect.width, rect.height);
        if (target.remaining() < rect.width * rect.height * 4) throw new java.nio.BufferOverflowException();
        for (int y = rect.y; y < rect.y + rect.height; y++) {
            target.put(bgra, (y * width + rect.x) * 4, rect.width * 4);
        }
    }

    private void checkRect(int x, int y, int w, int h) {
        if (x < 0 || y < 0 || w < 1 || h < 1 || w > width - x || h > height - y) {
            throw new IllegalArgumentException("Rectangle is outside the dynamic texture");
        }
    }
}
