package dev.minecraftue.bridge;

import net.minecraft.client.Camera;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.culling.Frustum;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.level.material.FogType;
import net.minecraft.world.phys.Vec3;
import org.joml.Matrix4f;

/** The pre-extraction renderer exposes a live Camera. Freeze the values consumed by one bridge frame. */
public final class LegacyCamera {
    final Vec3 pos;
    final Entity entity;
    final Matrix4f projectionMatrix;
    final Frustum frustum;
    final float tick, hudFov;
    final boolean initialized, isPanoramicMode;
    final FogType fogType;

    public LegacyCamera(Camera camera, GameRenderer renderer, Matrix4f view, Matrix4f projection, float hudFov, float tick) {
        this.pos = camera.getPosition();
        this.tick = tick;
        this.entity = camera.getEntity();
        this.initialized = camera.isInitialized();
        this.isPanoramicMode = renderer.isPanoramicMode();
        this.fogType = camera.getFluidInCamera();
        this.projectionMatrix = projection;
        this.hudFov = hudFov;
        this.frustum = new Frustum(view, projection);
        this.frustum.prepare(pos.x, pos.y, pos.z);
    }
}
