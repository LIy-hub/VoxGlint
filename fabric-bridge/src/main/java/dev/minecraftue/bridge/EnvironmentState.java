package dev.minecraftue.bridge;

import dev.minecraftue.bridge.mixin.ClientLevelAccessor;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.EndFlashState;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.core.component.DataComponents;
import net.minecraft.util.Mth;
import net.minecraft.world.attribute.EnvironmentAttributes;
import net.minecraft.world.effect.MobEffects;
import net.minecraft.world.entity.HumanoidArm;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.item.Items;
import net.minecraft.world.item.component.BlockItemStateProperties;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.LightLayer;

import java.nio.ByteBuffer;

record EnvironmentState(int dimension, int medium, int moonPhase, int flags,
                        float sunAngle, float globalRain, float thunder,
                        float localRain, float localSnow, float skyFlash,
                        int skyRgb, float fogR, float fogG, float fogB,
                        float gameTimeSec, float nightVision, float blindness, float darkness, float bossFog,
                        HeldLight heldLight) {
    private static final int OVERWORLD = 0;
    private static final int NETHER = 1;
    private static final int END = 2;
    private static final int OTHER = 3;
    private static final int WEATHER_CAPABILITY_KNOWN = 1 << 0;
    private static final int WEATHER_ALLOWED = 1 << 1;
    private static final int WEATHER_RAINING = 1 << 2;
    private static final int WEATHER_THUNDERING = 1 << 3;
    private static final int CAMERA_SKY_LIGHT_KNOWN = 1 << 4;
    private static final int CAMERA_SKY_LIGHT_ZERO = 1 << 5;
    private static final int CAMERA_SKY_LIGHT_BAND_SHIFT = 6;

    static EnvironmentState sample(Minecraft client, ClientLevel level, Camera camera, CameraRenderState state,
                                   float partialTick) {
        int dimension = level.dimension().equals(Level.NETHER) ? NETHER : switch (level.dimensionType().skybox()) {
            case OVERWORLD -> OVERWORLD;
            case END -> END;
            case NONE -> OTHER;
        };
        int medium = switch (state.fogType) {
            case WATER -> 1;
            case LAVA -> 2;
            case POWDER_SNOW -> 3;
            default -> 0;
        };
        var attributes = camera.attributeProbe();
        float degrees = Mth.positiveModulo(attributes.getValue(EnvironmentAttributes.SUN_ANGLE, partialTick), 360.0f);
        float sunAngle = (float) Math.toRadians(degrees);
        int moonPhase = attributes.getValue(EnvironmentAttributes.MOON_PHASE, partialTick).index() & 7;
        int sky = attributes.getValue(EnvironmentAttributes.SKY_COLOR, partialTick) & 0xFFFFFF;
        var fog = state.fogData.color;

        float globalRain = Mth.clamp(level.getRainLevel(partialTick), 0.0f, 1.0f);
        float thunder = Mth.clamp(level.getThunderLevel(partialTick), 0.0f, 1.0f);
        float localRain = 0.0f;
        float localSnow = 0.0f;
        int flags = weatherFlags(level);
        var eye = camera.blockPosition();
        if (dimension == OVERWORLD && level.getChunkSource().hasChunk(eye.getX() >> 4, eye.getZ() >> 4)) {
            flags |= CAMERA_SKY_LIGHT_KNOWN;
            int skyLight = level.getBrightness(LightLayer.SKY, eye);
            if (skyLight == 0) {
                flags |= CAMERA_SKY_LIGHT_ZERO;
            } else if (skyLight < 4) {
                flags |= skyLight << CAMERA_SKY_LIGHT_BAND_SHIFT;
            }
        }
        if ((flags & WEATHER_ALLOWED) != 0 && globalRain > 0.0f) {
            switch (level.getPrecipitationAt(eye)) {
                case RAIN -> localRain = globalRain;
                case SNOW -> localSnow = globalRain;
                case NONE -> { }
            }
        }
        int rawFlash = ((ClientLevelAccessor) level).minecraftUe$getSkyFlashTime();
        float lightningFlash = rawFlash > 0 ? Mth.clamp((rawFlash - partialTick) * 0.5f, 0.0f, 1.0f) : 0.0f;
        float endFlashIntensity = 0.0f;
        if (dimension == END) {
            EndFlashState endFlash = level.endFlashState();
            if (endFlash != null) {
                endFlashIntensity = Mth.clamp(endFlash.getIntensity(partialTick), 0.0f, 1.0f);
                if (endFlash.flashStartedThisTick()) {
                    // Preserve a crisp rising edge on the start tick even when partialTick is near zero.
                    endFlashIntensity = Math.max(endFlashIntensity, Mth.clamp(endFlash.getIntensity(1.0f), 0.01f, 1.0f));
                }
            }
        }
        float skyFlash = Math.max(lightningFlash, endFlashIntensity);
        float gameTimeSec = (float) (((level.getGameTime() % 1_728_000L) + partialTick) * 0.05);
        float nightVision = 0.0f;
        float blindness = 0.0f;
        float darkness = 0.0f;
        if (camera.entity() instanceof LivingEntity living) {
            if (living.hasEffect(MobEffects.NIGHT_VISION)) {
                nightVision = GameRenderer.nightVisionScale(living, partialTick);
            }
            var blindEffect = living.getEffect(MobEffects.BLINDNESS);
            if (blindEffect != null) {
                blindness = blindEffect.isInfiniteDuration() ? 1.0f : (blindEffect.getDuration() - partialTick) / 20.0f;
            }
            float blend = living.getEffectBlendFactor(MobEffects.DARKNESS, partialTick);
            if (blend > 0.0f) {
                float pulse = Math.max(0.0f, Mth.cos((living.tickCount - partialTick) * (float) Math.PI * 0.025f));
                float option = client.options.darknessEffectScale().get().floatValue();
                darkness = blend * (1.0f - 0.24f * option * (1.0f - pulse));
            }
        }
        float bossFog = client.gui.hud.getBossOverlay().shouldCreateWorldFog()
                ? 1.0f : client.gameRenderer.bossOverlayWorldDarkening(partialTick);
        var player = client.player;
        HeldLight held = HeldLight.NONE;
        if (player != null && camera.entity() == player && !player.isSpectator()) {
            HeldLight main = HeldLight.sample(player.getMainHandItem(), player.getMainArm());
            HeldLight off = HeldLight.sample(player.getOffhandItem(), player.getMainArm().getOpposite());
            held = main.level() >= off.level() ? main : off;
        }
        return new EnvironmentState(dimension, medium, moonPhase, flags,
                sunAngle, globalRain, thunder, localRain, localSnow, skyFlash,
                sky, fog.x, fog.y, fog.z, gameTimeSec, unit(nightVision), unit(blindness), unit(darkness), unit(bossFog), held);
    }

    private static float unit(float value) {
        return Mth.clamp(value, 0.0f, 1.0f);
    }

    private record HeldLight(int level, int side, int kelvin) {
        private static final HeldLight NONE = new HeldLight(0, 0, 0);

        static HeldLight sample(ItemStack stack, HumanoidArm arm) {
            if (stack.isEmpty()) {
                return NONE;
            }
            int level;
            if (stack.is(Items.LAVA_BUCKET)) {
                level = 15;
            } else if (stack.getItem() instanceof BlockItem item) {
                var properties = stack.getOrDefault(DataComponents.BLOCK_STATE, BlockItemStateProperties.EMPTY);
                level = properties.apply(item.getBlock().defaultBlockState()).getLightEmission();
            } else {
                return NONE;
            }
            return level <= 0 ? NONE : new HeldLight(Math.min(level, 15), arm == HumanoidArm.RIGHT ? 1 : 2, kelvin(stack));
        }

        private static int kelvin(ItemStack stack) {
            if (stack.is(Items.SOUL_TORCH) || stack.is(Items.SOUL_LANTERN) || stack.is(Items.SOUL_CAMPFIRE)) return 12000;
            if (stack.is(Items.SEA_LANTERN) || stack.is(Items.END_ROD)) return 7600;
            if (stack.is(Items.LAVA_BUCKET) || stack.is(Items.REDSTONE_TORCH)) return 1850;
            if (stack.is(Items.TORCH) || stack.is(Items.LANTERN) || stack.is(Items.CAMPFIRE)) return 2400;
            return 4100;
        }
    }

    static int weatherFlags(Level level) {
        return WEATHER_CAPABILITY_KNOWN | (level.canHaveWeather() ? WEATHER_ALLOWED : 0)
                | (level.isRaining() ? WEATHER_RAINING : 0) | (level.isThundering() ? WEATHER_THUNDERING : 0);
    }

    ByteBuffer encode(int scene) {
        return BridgeWire.frame(BridgeWire.ENVIRONMENT_STATE, BridgeWire.ENVIRONMENT_STATE_BYTES)
                .putInt(scene)
                .put((byte) dimension).put((byte) medium).put((byte) moonPhase).put((byte) flags)
                .putFloat(sunAngle).putFloat(globalRain).putFloat(thunder)
                .putFloat(localRain).putFloat(localSnow).putFloat(skyFlash)
                .putInt(skyRgb)
                .putFloat(fogR).putFloat(fogG).putFloat(fogB)
                .putFloat(gameTimeSec)
                .putFloat(nightVision).putFloat(blindness).putFloat(darkness).putFloat(bossFog)
                .put((byte) heldLight.level).put((byte) heldLight.side).putShort((short) heldLight.kelvin)
                .flip();
    }
}
