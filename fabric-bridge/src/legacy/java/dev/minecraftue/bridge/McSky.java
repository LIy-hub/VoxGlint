package dev.minecraftue.bridge;

import dev.minecraftue.bridge.mixin.FogColorAccessor;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.core.BlockPos;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.dimension.BuiltinDimensionTypes;

import static dev.minecraftue.bridge.EnvironmentState.*;

final class McSky {
    private McSky() {}
    record Sky(int dimension, float angle, int phase, int color, float fogR, float fogG, float fogB, float endFlash) {}
    static Sky sample(ClientLevel level, Camera camera, CameraRenderState state, float partialTick) {
        var effects = level.dimensionType().effectsLocation();
        int dimension = effects.equals(BuiltinDimensionTypes.NETHER_EFFECTS) ? NETHER
                : effects.equals(BuiltinDimensionTypes.END_EFFECTS) ? END
                : effects.equals(BuiltinDimensionTypes.OVERWORLD_EFFECTS) ? OVERWORLD : OTHER;
        var color = level.getSkyColor(state.pos, partialTick);
        int rgb = BridgeMath.clamp((int) (color.x * 255), 0, 255) << 16
                | BridgeMath.clamp((int) (color.y * 255), 0, 255) << 8 | BridgeMath.clamp((int) (color.z * 255), 0, 255);
        // No EndFlashState before 26.x. Vanilla lightning is handled by the shared sampler.
        return new Sky(dimension, level.getSunAngle(0), level.getMoonPhase() & 7, rgb,
                FogColorAccessor.minecraftUe$red(), FogColorAccessor.minecraftUe$green(), FogColorAccessor.minecraftUe$blue(), 0);
    }
    static float darkness(LivingEntity e, float tick) {
        return McView.darkness(e, tick);
    }
    static float nightVision(LivingEntity e, float tick) { return GameRenderer.getNightVisionScale(e, tick); }
    static float bossFog(Minecraft client, float tick) {
        return client.gui.getBossOverlay().shouldCreateWorldFog() ? 1 : client.gameRenderer.getDarkenWorldAmount(tick);
    }
    static boolean weather(Level level) { return level.dimensionType().hasSkyLight() && !level.dimensionType().hasCeiling(); }
    static Biome.Precipitation precipitation(ClientLevel level, BlockPos pos) {
        return level.getBiome(pos).value().getPrecipitationAt(pos);
    }
}
