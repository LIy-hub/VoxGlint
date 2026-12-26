package dev.minecraftue.bridge;

import dev.minecraftue.api.Material;
import dev.minecraftue.bridge.diag.MissedCaptureTracker;
import dev.minecraftue.bridge.translator.TranslatorHost;

import java.util.Map;
import java.util.function.ToIntFunction;

import static dev.minecraftue.bridge.diag.MissedCaptureTracker.Reason.*;

/** Reused by the capture thread. A translator callback either fits in full or owns no scene resources. */
final class DynamicAdmission {
    static final int RESOURCE_ABSENT = -2;
    enum Result {
        READY, INTENTIONAL_HIDE, TEXTURE_PENDING, RESOURCE_MISSING, INSTANCE_LIMIT, VERTEX_LIMIT, LIGHT_LIMIT, CAPABILITY_MISSING;

        boolean admitted() { return this == READY || this == INTENTIONAL_HIDE; }
    }

    private int[] textures = new int[8];
    private int[] additive = new int[8];
    private long unsupported, vertexLimit, instanceLimit, texturePending, resourceMissing, lightLimit, unsupportedLights;
    private boolean omittedLayers, omittedLights;

    void reset() { unsupported = vertexLimit = instanceLimit = texturePending = resourceMissing = lightLimit = unsupportedLights = 0; }

    Map<String, Long> deferred() {
        return Map.of("unsupportedMaterial", unsupported, "instanceLimit", instanceLimit,
                "vertexLimit", vertexLimit, "texturePending", texturePending,
                "resourceMissing", resourceMissing, "lightLimit", lightLimit, "unsupportedLights", unsupportedLights);
    }

    Result prepare(TranslatorHost.Submission group, int vertices, int slots, int lightSlots,
                   boolean lightsSupported, boolean layered, ToIntFunction<Material.TextureSource> resolve) {
        var parts = group.parts();
        var lights = group.lights();
        omittedLayers = false;
        omittedLights = !lights.isEmpty() && !lightsSupported;
        if (omittedLights) {
            unsupportedLights++;
            if (MissedCaptureTracker.hooksEnabled) {
                MissedCaptureTracker.note(TRANSLATOR_CAPABILITY_MISSING, group.scope().translatorId() + " API lights", 1);
            }
            if (parts.isEmpty()) return Result.CAPABILITY_MISSING;
        } else if (lights.size() > lightSlots) {
            lightLimit++;
            if (MissedCaptureTracker.hooksEnabled) {
                MissedCaptureTracker.note(TRANSLATOR_LIGHT_LIMIT, group.scope().translatorId(), 1);
            }
            return Result.LIGHT_LIMIT;
        }
        if (parts.isEmpty()) return lights.isEmpty() ? Result.INTENTIONAL_HIDE : Result.READY;
        int instances = 0, required = 0;
        for (var part : parts) {
            boolean additiveLayer = part.model().additive() != null;
            int passes = additiveLayer && layered ? 2 : 1;
            omittedLayers |= additiveLayer && !layered;
            instances += passes;
            required += passes * part.model().mesh().vertices().size();
        }
        if (omittedLayers) {
            unsupported++;
            if (MissedCaptureTracker.hooksEnabled) {
                MissedCaptureTracker.note(TRANSLATOR_CAPABILITY_MISSING, group.scope().translatorId() + " additive layer", 1);
            }
        }
        if (instances > slots) {
            instanceLimit++;
            if (MissedCaptureTracker.hooksEnabled) {
                MissedCaptureTracker.note(INSTANCE_LIMIT, group.scope().translatorId() + " needs " + instances
                        + ", available " + slots, 1);
            }
            return Result.INSTANCE_LIMIT;
        }
        if (required > vertices) {
            vertexLimit++;
            if (MissedCaptureTracker.hooksEnabled) {
                MissedCaptureTracker.note(VERTEX_LIMIT, group.scope().translatorId() + " needs " + required
                        + ", available " + vertices, 1);
            }
            return Result.VERTEX_LIMIT;
        }
        if (parts.size() > textures.length) {
            textures = new int[parts.size()];
            additive = new int[parts.size()];
        }
        boolean ready = true;
        boolean absent = false;
        // Keep requesting every missing texture so a multi-part model needn't warm up one part at a time.
        for (int i = 0; i < parts.size(); ++i) {
            var model = parts.get(i).model();
            textures[i] = resolve.applyAsInt(model.material().texture());
            boolean hasAdditive = layered && model.additive() != null;
            additive[i] = hasAdditive ? resolve.applyAsInt(model.additive()) : -1;
            if (textures[i] < 0 || hasAdditive && additive[i] < 0) {
                ready = false;
                absent |= textures[i] == RESOURCE_ABSENT || additive[i] == RESOURCE_ABSENT;
                if (textures[i] < 0) noteMissingTexture(group, model.material().texture(), textures[i]);
                if (hasAdditive && additive[i] < 0) noteMissingTexture(group, model.additive(), additive[i]);
            }
        }
        if (ready) return Result.READY;
        if (absent) {
            resourceMissing++;
            return Result.RESOURCE_MISSING;
        }
        texturePending++;
        return Result.TEXTURE_PENDING;
    }

    private static void noteMissingTexture(TranslatorHost.Submission group, Material.TextureSource source, int id) {
        if (!MissedCaptureTracker.hooksEnabled) return;
        String detail = source instanceof Material.ResourceId resource ? resource.id() : source.getClass().getSimpleName();
        MissedCaptureTracker.note(id == RESOURCE_ABSENT ? TRANSLATOR_RESOURCE_MISSING : TEXTURE_UNAVAILABLE,
                group.scope().translatorId() + " · " + detail, 1);
    }

    int texture(int index) { return textures[index]; }
    int additiveTexture(int index) { return additive[index]; }
    boolean omittedLayers() { return omittedLayers; }
    boolean omittedLights() { return omittedLights; }
}
