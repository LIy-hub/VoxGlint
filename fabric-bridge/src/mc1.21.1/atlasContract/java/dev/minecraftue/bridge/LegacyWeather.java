package dev.minecraftue.bridge;

import net.minecraft.core.BlockPos;
import net.minecraft.gametest.framework.GameTestServer;
import net.minecraft.gametest.framework.TestFunction;
import net.minecraft.network.protocol.game.ClientboundAddEntityPacket;
import net.minecraft.server.level.ServerEntity;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.packs.repository.PackRepository;
import net.minecraft.world.entity.LightningBolt;
import net.minecraft.world.level.storage.LevelStorageSource;

import java.util.List;

abstract class LegacyWeather {
    static GameTestServer start(LevelStorageSource.LevelStorageAccess access, PackRepository packs,
                                TestFunction weather) throws Exception {
        return GameTestServer.create(Thread.currentThread(), access, packs, List.of(weather), BlockPos.ZERO);
    }

    static ClientboundAddEntityPacket packet(ServerLevel world, LightningBolt bolt) {
        var tracking = new ServerEntity(world, bolt, 1, false, packet -> {});
        return (ClientboundAddEntityPacket) bolt.getAddEntityPacket(tracking);
    }
}
