package dev.minecraftue.bridge;

import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.core.registries.Registries;
import net.minecraft.gametest.framework.GameTestServer;
import net.minecraft.network.protocol.game.ClientboundAddEntityPacket;
import net.minecraft.resources.ResourceKey;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.packs.repository.PackRepository;
import net.minecraft.world.entity.EntityType;
import net.minecraft.world.entity.LightningBolt;
import net.minecraft.world.level.storage.LevelStorageSource;

final class TestLightning extends LegacyWeather {
    static GameTestServer create(LevelStorageSource.LevelStorageAccess access, PackRepository packs) throws Exception {
        var weather = new net.minecraft.gametest.framework.TestFunction("voxglint", "weather", "empty", 100, 0,
                true, helper -> {
                    helper.assertTrue((EnvironmentState.weatherFlags(helper.getLevel()) & 2) != 0,
                            "Overworld must support weather");
                    helper.succeed();
                });
        return start(access, packs, weather);
    }

    static void weather(GameTestServer server, int clear, int duration, boolean rain, boolean thunder) {
        server.overworld().setWeatherParameters(clear, duration, rain, thunder);
    }

    static net.minecraft.core.Holder.Reference<net.minecraft.world.entity.EntityType<?>> type() {
        return BuiltInRegistries.ENTITY_TYPE.getHolderOrThrow(
                ResourceKey.create(Registries.ENTITY_TYPE, McResources.vanilla("lightning_bolt")));
    }

    static LightningBolt receive(ServerLevel world, ClientboundAddEntityPacket packet) {
        if (packet.getType() != EntityType.LIGHTNING_BOLT) throw new AssertionError("Unexpected entity type");
        return new LightningBolt(EntityType.LIGHTNING_BOLT, world);
    }
}
