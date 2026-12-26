package dev.minecraftue.api;

/** Adds parts in the same source context without taking ownership of vanilla capture. */
@FunctionalInterface
public interface PartHook {
    void attach(Translator.Context context, Translator.FrameOutput output);
}
