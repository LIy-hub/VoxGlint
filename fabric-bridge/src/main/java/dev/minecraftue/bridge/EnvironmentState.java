package dev.minecraftue.bridge;

import dev.minecraftue.bridge.mixin.ClientLevelAccessor;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.core.Holder;
import net.minecraft.util.Mth;
import net.minecraft.world.effect.MobEffects;
import net.minecraft.world.entity.HumanoidArm;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.item.Items;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.Biomes;

import java.nio.ByteBuffer;

record EnvironmentState(int dimension, int medium, int moonPhase, int flags,
                        float sunAngle, float globalRain, float thunder,
                        float localRain, float localSnow, float skyFlash,
                        int skyRgb, float fogR, float fogG, float fogB,
                        float gameTimeSec, float nightVision, float blindness, float darkness, float bossFog,
                        HeldLight heldLight,
                        int netherBiome, int netherFlags, float fireResistance) {
    static final int OVERWORLD = 0;
    static final int NETHER = 1;
    static final int END = 2;
    static final int OTHER = 3;
    static final int NETHER_BIOME_UNKNOWN = 0;
    static final int NETHER_BIOME_WASTES = 1;
    static final int NETHER_BIOME_CRIMSON_FOREST = 2;
    static final int NETHER_BIOME_WARPED_FOREST = 3;
    static final int NETHER_BIOME_SOUL_SAND_VALLEY = 4;
    static final int NETHER_BIOME_BASALT_DELTAS = 5;
    static final int NETHER_FLAG_FIRE_RESISTANCE = 1 << 0;
    private static final int WEATHER_CAPABILITY_KNOWN = 1 << 0;
    private static final int WEATHER_ALLOWED = 1 << 1;
    private static final int WEATHER_RAINING = 1 << 2;
    private static final int WEATHER_THUNDERING = 1 << 3;
    private static final int CAMERA_SKY_LIGHT_KNOWN = 1 << 4;
    private static final int CAMERA_SKY_LIGHT_ZERO = 1 << 5;
    private static final int CAMERA_SKY_LIGHT_BAND_SHIFT = 6;

    static EnvironmentState sample(Minecraft client, ClientLevel level, Camera camera, CameraRenderState state,
                                   float partialTick, FluidRuns.Profile eyeProfile) {
        var sky = McSky.sample(level, camera, state, partialTick);
        int dimension = sky.dimension();
        int profileMedium = eyeProfile == null ? 0 : eyeProfile.family();
        int medium = profileMedium != 0 ? profileMedium - 1 : switch (state.fogType) {
            case WATER -> 1;
            case LAVA -> 2;
            case POWDER_SNOW -> 3;
            default -> 0;
        };
        float globalRain = BridgeMath.clamp(level.getRainLevel(partialTick), 0.0f, 1.0f);
        float thunder = BridgeMath.clamp(level.getThunderLevel(partialTick), 0.0f, 1.0f);
        float localRain = 0.0f;
        float localSnow = 0.0f;
        int flags = weatherFlags(level);
        var eye = McView.block(camera);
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
            switch (McSky.precipitation(level, eye)) {
                case RAIN -> localRain = globalRain;
                case SNOW -> localSnow = globalRain;
                case NONE -> { }
            }
        }
        int rawFlash = ((ClientLevelAccessor) level).minecraftUe$getSkyFlashTime();
        float lightningFlash = rawFlash > 0 ? BridgeMath.clamp((rawFlash - partialTick) * 0.5f, 0.0f, 1.0f) : 0.0f;
        float skyFlash = Math.max(lightningFlash, sky.endFlash());
        float gameTimeSec = (float) (((level.getGameTime() % 1_728_000L) + partialTick) * 0.05);
        float nightVision = 0.0f;
        float blindness = 0.0f;
        float darkness = 0.0f;
        int netherFlags = 0;
        float fireResistance = 0.0f;
        if (McView.entity(camera) instanceof LivingEntity living) {
            nightVision = nightVisionStrength(living, partialTick);
            blindness = blindnessStrength(living, partialTick);
            darkness = darknessStrength(client, living, partialTick);
            var fireResEffect = living.getEffect(MobEffects.FIRE_RESISTANCE);
            if (fireResEffect != null) {
                netherFlags |= NETHER_FLAG_FIRE_RESISTANCE;
                fireResistance = fireResistanceStrength(fireResEffect.isInfiniteDuration(), fireResEffect.getDuration(), partialTick);
            }
        }
        int netherBiome = dimension == NETHER ? netherBiome(level.getBiome(eye)) : NETHER_BIOME_UNKNOWN;
        float bossFog = bossFogStrength(client, partialTick);
        var player = client.player;
        HeldLight held = HeldLight.NONE;
        if (player != null && McView.entity(camera) == player && !player.isSpectator()) {
            HeldLight main = HeldLight.sample(player.getMainHandItem(), player.getMainArm());
            HeldLight off = HeldLight.sample(player.getOffhandItem(), player.getMainArm().getOpposite());
            held = main.level() >= off.level() ? main : off;
        }
        int fog = eyeProfile != null && eyeProfile.custom() ? eyeProfile.fog() : -1;
        return new EnvironmentState(dimension, medium, sky.phase(), flags,
                sky.angle(), globalRain, thunder, localRain, localSnow, skyFlash,
                sky.color(), fog < 0 ? sky.fogR() : (fog >> 16) / 255f,
                fog < 0 ? sky.fogG() : (fog >> 8 & 255) / 255f,
                fog < 0 ? sky.fogB() : (fog & 255) / 255f, gameTimeSec, unit(nightVision), unit(blindness), unit(darkness), unit(bossFog), held,
                netherBiome, netherFlags, unit(fireResistance));
    }

    static int netherBiome(Holder<Biome> biome) {
        if (biome == null) return NETHER_BIOME_UNKNOWN;
        if (biome.is(Biomes.NETHER_WASTES)) return NETHER_BIOME_WASTES;
        if (biome.is(Biomes.CRIMSON_FOREST)) return NETHER_BIOME_CRIMSON_FOREST;
        if (biome.is(Biomes.WARPED_FOREST)) return NETHER_BIOME_WARPED_FOREST;
        if (biome.is(Biomes.SOUL_SAND_VALLEY)) return NETHER_BIOME_SOUL_SAND_VALLEY;
        if (biome.is(Biomes.BASALT_DELTAS)) return NETHER_BIOME_BASALT_DELTAS;
        return NETHER_BIOME_UNKNOWN;
    }

    static float fireResistanceStrength(boolean infinite, int duration, float partialTick) {
        return unit(infinite || duration > 100 ? 1.0f : (duration - partialTick) / 100.0f);
    }

    static float nightVisionStrength(LivingEntity living, float partialTick) {
        return living.hasEffect(MobEffects.NIGHT_VISION)
                ? unit(McSky.nightVision(living, partialTick))
                : 0.0f;
    }

    static float blindnessStrength(LivingEntity living, float partialTick) {
        var blindEffect = living.getEffect(MobEffects.BLINDNESS);
        if (blindEffect == null) {
            return 0.0f;
        }
        return unit(blindEffect.isInfiniteDuration() ? 1.0f : (blindEffect.getDuration() - partialTick) / 20.0f);
    }

    static float darknessStrength(Minecraft client, LivingEntity living, float partialTick) {
        float blend = McSky.darkness(living, partialTick);
        if (blend <= 0.0f) {
            return 0.0f;
        }
        float pulse = Math.max(0.0f, Mth.cos((living.tickCount - partialTick) * (float) Math.PI * 0.025f));
        float option = client.options.darknessEffectScale().get().floatValue();
        return unit(blend * (1.0f - 0.24f * option * (1.0f - pulse)));
    }

    static float bossFogStrength(Minecraft client, float partialTick) {
        return unit(McSky.bossFog(client, partialTick));
    }

    private static float unit(float value) {
        return BridgeMath.clamp(value, 0.0f, 1.0f);
    }

    record HeldLight(int level, int side, int kelvin) {
        static final HeldLight NONE = new HeldLight(0, 0, 0);

        static HeldLight sample(ItemStack stack, HumanoidArm arm) {
            if (stack.isEmpty()) {
                return NONE;
            }
            int level;
            if (stack.is(Items.LAVA_BUCKET)) {
                level = 15;
            } else if (stack.getItem() instanceof BlockItem item) {
                level = McBlocks.heldEmission(stack, item);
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
        // The old Level.isRaining() also reflects synced overworld rain in a dimension with no weather.
        if (!McSky.weather(level)) return WEATHER_CAPABILITY_KNOWN;
        return WEATHER_CAPABILITY_KNOWN | WEATHER_ALLOWED
                | (level.isRaining() ? WEATHER_RAINING : 0) | (level.isThundering() ? WEATHER_THUNDERING : 0);
    }

    ByteBuffer encode(int scene) {
        return encode(scene, false);
    }

    ByteBuffer encode(int scene, boolean extendedNether) {
        return encode(scene, extendedNether, null);
    }

    ByteBuffer encode(int scene, boolean extendedNether, FluidRuns.Profile profile) {
        boolean extra = extendedNether && profile != null && profile.custom();
        int payloadBytes = extendedNether ? BridgeWire.ENVIRONMENT_STATE_NETHER_BYTES : BridgeWire.ENVIRONMENT_STATE_BYTES;
        ByteBuffer frame = BridgeWire.frame(BridgeWire.ENVIRONMENT_STATE, payloadBytes + (extra ? 8 : 0))
                .putInt(scene)
                .put((byte) dimension).put((byte) medium).put((byte) moonPhase).put((byte) flags)
                .putFloat(sunAngle).putFloat(globalRain).putFloat(thunder)
                .putFloat(localRain).putFloat(localSnow).putFloat(skyFlash)
                .putInt(skyRgb)
                .putFloat(fogR).putFloat(fogG).putFloat(fogB)
                .putFloat(gameTimeSec)
                .putFloat(nightVision).putFloat(blindness).putFloat(darkness).putFloat(bossFog)
                .put((byte) heldLight.level).put((byte) heldLight.side).putShort((short) heldLight.kelvin);
        if (extendedNether) {
            frame.put((byte) netherBiome).put((byte) netherFlags).putShort((short) 0).putFloat(fireResistance);
        }
        if (extra) frame.putInt(0x01000000 | profile.tint()).putShort((short)profile.options()).putShort((short)0);
        return frame.flip();
    }
}
