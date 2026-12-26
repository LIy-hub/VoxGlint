package dev.minecraftue.api;

import java.util.Collections;
import java.util.Map;
import java.util.Objects;
import java.util.TreeMap;

/** Named child models, relative to the root. */
public final class RigidRig {
    private final Map<String, Model> parts;

    public RigidRig(Map<String, Model> parts) {
        if (parts.isEmpty() || parts.size() > 2048) throw new IllegalArgumentException("Invalid rig part count");
        TreeMap<String, Model> ordered = new TreeMap<>();
        parts.forEach((name, model) -> {
            if (name.isBlank()) throw new IllegalArgumentException("Empty rig part name");
            ordered.put(name, Objects.requireNonNull(model));
        });
        this.parts = Collections.unmodifiableMap(ordered);
    }

    public Map<String, Model> parts() { return parts; }
}
