package dev.minecraftue.bridge;

import net.minecraft.client.DeltaTracker;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.world.entity.Entity;

/** Snapshot both interpolation clocks once. A frozen entity follows world time even when the camera moves. */
public record McFrameTime(float camera, float world, float running) {
    public static McFrameTime sample(GameRenderer renderer, DeltaTracker delta) {
        return new McFrameTime(McView.tick(McView.main(renderer), delta),
                delta.getGameTimeDeltaPartialTick(false), delta.getGameTimeDeltaPartialTick(true));
    }

    float entity(ClientLevel level, Entity entity) {
        return level.tickRateManager().isEntityFrozen(entity) ? world : running;
    }
}
