package dev.minecraftue.bridge;

import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;

/** Remove the oldest entry without a get() that would reorder an access-ordered cache. */
final class OrderedEntries {
    private OrderedEntries() {}

    static <K, V> V removeFirst(LinkedHashMap<K, V> entries) {
        return removeFirst(entries.values().iterator());
    }

    static <E> E removeFirst(LinkedHashSet<E> entries) {
        return removeFirst(entries.iterator());
    }

    private static <E> E removeFirst(Iterator<E> entries) {
        E first = entries.next();
        entries.remove();
        return first;
    }
}
