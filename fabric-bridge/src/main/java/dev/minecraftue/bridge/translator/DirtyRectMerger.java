package dev.minecraftue.bridge.translator;

import dev.minecraftue.api.DynamicTexture.Rect;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;

public final class DirtyRectMerger {
    public static final int PATCH_BYTES_PER_FRAME = 256 * 1024;

    private DirtyRectMerger() {}

    public static List<Rect> merge(int width, int height, List<Rect> dirty) {
        List<Rect> merged = new ArrayList<>();
        for (Rect rect : dirty) {
            for (int i = 0; i < merged.size();) {
                Rect old = merged.get(i);
                int left = Math.min(rect.x(), old.x()), top = Math.min(rect.y(), old.y());
                int right = Math.max(rect.x() + rect.width(), old.x() + old.width());
                int bottom = Math.max(rect.y() + rect.height(), old.y() + old.height());
                if (right - left <= rect.width() + old.width() && bottom - top <= rect.height() + old.height()) {
                    rect = new Rect(left, top, right - left, bottom - top);
                    merged.remove(i);
                    i = 0;
                } else {
                    i++;
                }
            }
            merged.add(rect);
        }
        long area = merged.stream().mapToLong(rect -> (long) rect.width() * rect.height()).sum();
        return merged.size() > 16 || area * 5 > (long) width * height * 3
                ? List.of(new Rect(0, 0, width, height)) : List.copyOf(merged);
    }

    /** Takes whole scanlines, retaining untransmitted regions in order. Reserve ten wire bytes per region. */
    public static List<Rect> takeSlice(ArrayDeque<Rect> pending) {
        List<Rect> slice = new ArrayList<>();
        int budget = PATCH_BYTES_PER_FRAME - 15;
        while (!pending.isEmpty() && slice.size() < 16) {
            Rect rect = pending.getFirst();
            int rowBytes = rect.width() * 4;
            int rows = Math.min(rect.height(), (budget - 10) / rowBytes);
            if (rows <= 0) break;
            pending.removeFirst();
            slice.add(new Rect(rect.x(), rect.y(), rect.width(), rows));
            budget -= rowBytes * rows + 10;
            if (rows < rect.height()) {
                pending.addFirst(new Rect(rect.x(), rect.y() + rows, rect.width(), rect.height() - rows));
            }
        }
        return slice;
    }
}
