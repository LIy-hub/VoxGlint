package dev.minecraftue.api;

import java.util.Objects;

@FunctionalInterface
public interface Translator {
    /**
     * A successful claim replaces vanilla capture, including when it deliberately emits nothing.
     * On a capable peer, a callback's geometry and dependent lights are admitted together. An unavailable
     * texture or exhausted budget defers the group and retains eligible vanilla capture. Older peers keep
     * the base geometry when an optional additive pass or API light is unsupported. A light-only claim
     * needs an available light slot to replace vanilla capture. Use a separate light-only hook for lights
     * that should be selected independently of any geometry.
     */
    void translate(Context context, FrameOutput output);

    default void onWorldReset(Channel channel) {}

    enum Kind { ENTITY, BLOCK_ENTITY, WORLD }

    /** Source is the native object for this callback only. The API does not link its class. */
    record Context(Channel channel, Kind kind, String typeId, Object source, Object sourceKey, int scene,
                   double x, double y, double z, float partialTick) {
        public Context {
            Objects.requireNonNull(channel);
            Objects.requireNonNull(kind);
            Objects.requireNonNull(typeId);
            Objects.requireNonNull(source);
            Objects.requireNonNull(sourceKey);
        }
    }

    /** Instance IDs must be unique within the same callback context and stable across frames. */
    interface FrameOutput {
        default void model(int localId, Model model, RigInstance.PartPose worldPose, Visibility visibility) {
            model(localId, model, worldPose, visibility, false);
        }

        /** forceShadow keeps the model's shadow inside an API light radius, if material and visibility permit it. */
        void model(int localId, Model model, RigInstance.PartPose worldPose, Visibility visibility, boolean forceShadow);
        void rig(int localId, RigInstance instance);
        void light(Light light);
    }
}
