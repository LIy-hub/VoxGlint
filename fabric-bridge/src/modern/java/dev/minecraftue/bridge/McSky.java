package dev.minecraftue.bridge;

import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.core.BlockPos;
import net.minecraft.util.Mth;
import net.minecraft.world.effect.MobEffects;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.biome.Biome;

import static dev.minecraftue.bridge.EnvironmentState.*;
import net.minecraft.client.renderer.EndFlashState;
import net.minecraft.world.attribute.EnvironmentAttributes;

final class McSky {
    private McSky() {}
    record Sky(int dimension, float angle, int phase, int color, float fogR, float fogG, float fogB, float endFlash) {}
    static Sky sample(ClientLevel level, Camera camera, CameraRenderState state, float partialTick) {
        int dimension = level.dimension().equals(Level.NETHER) ? NETHER : switch (level.dimensionType().skybox()) {
            case OVERWORLD -> OVERWORLD;
            case END -> END;
            case NONE -> OTHER;
        };
        var attributes = camera.attributeProbe();
        // Sample sun angle at the exact tick boundary (environment packets publish once per tick)
        // so random first-frame partialTick values do not jitter directional shadow rotations.
        float degrees = Mth.positiveModulo(attributes.getValue(EnvironmentAttributes.SUN_ANGLE, 0.0f), 360.0f);
        float sunAngle = (float) Math.toRadians(degrees);
        int moonPhase = attributes.getValue(EnvironmentAttributes.MOON_PHASE, partialTick).index() & 7;
        int sky = McScene.skyRgb(attributes.getValue(EnvironmentAttributes.SKY_COLOR, partialTick));
        var fog = state.fogData.color;

        float endFlashIntensity = 0.0f;
        if (dimension == END) {
            EndFlashState endFlash = level.endFlashState();
            if (endFlash != null) {
                endFlashIntensity = Math.clamp(endFlash.getIntensity(partialTick), 0.0f, 1.0f);
                if (endFlash.flashStartedThisTick()) {
                    // Preserve a crisp rising edge on the start tick even when partialTick is near zero.
                    endFlashIntensity = Math.max(endFlashIntensity, Math.clamp(endFlash.getIntensity(1.0f), 0.01f, 1.0f));
                }
            }
        }
        return new Sky(dimension, sunAngle, moonPhase, sky, fog.x, fog.y, fog.z, endFlashIntensity);
    }
    static float darkness(LivingEntity e, float tick) { return e.getEffectBlendFactor(MobEffects.DARKNESS, tick); }
    static float nightVision(LivingEntity e, float tick) { return GameRenderer.nightVisionScale(e, tick); }
    static float bossFog(Minecraft client, float tick) {
        return client.gui.hud.getBossOverlay().shouldCreateWorldFog() ? 1 : client.gameRenderer.bossOverlayWorldDarkening(tick);
    }
    static boolean weather(Level level) { return level.canHaveWeather(); }
    static Biome.Precipitation precipitation(ClientLevel level, BlockPos pos) { return level.getPrecipitationAt(pos); }
}
