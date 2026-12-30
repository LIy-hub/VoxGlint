package dev.minecraftue.bridge.translator;

import dev.minecraftue.api.Light;

import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.List;

public final class ApiLightStream {
    public record Entry(int id, TranslatorHost.Lamp lamp) {}
    private record Key(TranslatorHost.Scope scope, int localId) {}

    private final HashMap<Key, Integer> previous = new HashMap<>();
    private int nextId;
    private boolean wrapped;

    public List<Entry> select(List<TranslatorHost.Lamp> lights, double x, double y, double z, int limit) {
        return select(List.of(), lights, x, y, z, limit);
    }

    public List<Entry> select(List<TranslatorHost.Lamp> reserved, List<TranslatorHost.Lamp> independent,
                              double x, double y, double z, int limit) {
        if (reserved.size() > limit) throw new IllegalArgumentException("Reserved lights exceed the scene limit");
        List<TranslatorHost.Lamp> candidates = new ArrayList<>(reserved.size() + independent.size());
        candidates.addAll(reserved);
        candidates.addAll(independent);
        candidates.subList(reserved.size(), candidates.size())
                .sort(Comparator.comparingDouble(lamp -> distanceSquared(lamp.light(), x, y, z)));
        var result = new ArrayList<Entry>(Math.min(limit, candidates.size()));
        var selected = new HashMap<Key, Integer>();
        for (TranslatorHost.Lamp lamp : candidates) {
            if (result.size() == limit) break;
            Key key = new Key(lamp.scope(), lamp.light().localId());
            if (selected.containsKey(key)) continue;
            Integer id = previous.get(key);
            if (id == null) {
                // The viewer reserves the high bit for automatic entity and particle lights.
                do {
                    if (nextId == Integer.MAX_VALUE) {
                        nextId = 0;
                        wrapped = true;
                    }
                    ++nextId;
                } while (wrapped && previous.containsValue(nextId));
                id = nextId;
            }
            selected.put(key, id);
            result.add(new Entry(id, lamp));
        }
        previous.clear();
        previous.putAll(selected);
        return List.copyOf(result);
    }

    private static double distanceSquared(Light light, double x, double y, double z) {
        double dx = light.x() - x, dy = light.y() - y, dz = light.z() - z;
        return dx * dx + dy * dy + dz * dz;
    }

    public void reset() {
        previous.clear();
        nextId = 0;
        wrapped = false;
    }
}
