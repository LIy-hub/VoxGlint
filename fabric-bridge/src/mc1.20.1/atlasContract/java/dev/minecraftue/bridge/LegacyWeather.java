package dev.minecraftue.bridge;

import net.minecraft.core.BlockPos;
import net.minecraft.gametest.framework.GameTestBatch;
import net.minecraft.gametest.framework.GameTestServer;
import net.minecraft.gametest.framework.TestFunction;
import net.minecraft.network.protocol.game.ClientboundAddEntityPacket;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.packs.repository.PackRepository;
import net.minecraft.world.entity.LightningBolt;
import net.minecraft.world.level.storage.LevelStorageSource;

import java.util.List;

abstract class LegacyWeather {
    static GameTestServer start(LevelStorageSource.LevelStorageAccess access, PackRepository packs,
                                TestFunction weather) throws Exception {
        var batch = new GameTestBatch("voxglint", List.of(weather), null, null);
        return GameTestServer.create(Thread.currentThread(), access, packs, List.of(batch), BlockPos.ZERO);
    }

    static ClientboundAddEntityPacket packet(ServerLevel world, LightningBolt bolt) {
        return (ClientboundAddEntityPacket) bolt.getAddEntityPacket();
    }
}
