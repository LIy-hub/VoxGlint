package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.world.entity.Entity;

/** Before tick freezing, camera, world and entities all use renderLevel's partial tick. */
public record McFrameTime(float camera) {
    public float running() { return camera; }
    float world() { return camera; }
    float entity(ClientLevel level, Entity entity) { return camera; }
}
