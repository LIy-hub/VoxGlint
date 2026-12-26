package dev.minecraftue.bridge;

import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.core.registries.Registries;
import net.minecraft.gametest.framework.GameTestServer;
import net.minecraft.network.protocol.Packet;
import net.minecraft.network.protocol.game.ClientGamePacketListener;
import net.minecraft.network.protocol.game.ClientboundAddEntityPacket;
import net.minecraft.resources.Identifier;
import net.minecraft.resources.ResourceKey;
import net.minecraft.server.level.ServerEntity;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.level.ServerPlayer;
import net.minecraft.server.packs.repository.PackRepository;
import net.minecraft.world.entity.EntityTypes;
import net.minecraft.world.entity.LightningBolt;
import net.minecraft.world.level.storage.LevelStorageSource;

import java.util.Optional;
import java.util.function.Predicate;

final class TestLightning {
    static GameTestServer create(LevelStorageSource.LevelStorageAccess access, PackRepository packs) throws Exception {
        return GameTestServer.create(Thread.currentThread(), access, packs, Optional.empty(), false, 1);
    }

    static void weather(GameTestServer server, int clear, int duration, boolean rain, boolean thunder) {
        server.setWeatherParameters(clear, duration, rain, thunder);
    }

    static net.minecraft.core.Holder.Reference<net.minecraft.world.entity.EntityType<?>> type() {
        return BuiltInRegistries.ENTITY_TYPE.getOrThrow(
                ResourceKey.create(Registries.ENTITY_TYPE, Identifier.withDefaultNamespace("lightning_bolt")));
    }

    static ClientboundAddEntityPacket packet(ServerLevel world, LightningBolt serverBolt) {
        return (ClientboundAddEntityPacket) serverBolt.getAddEntityPacket(track(world, serverBolt));
    }

    private static ServerEntity track(ServerLevel world, LightningBolt serverBolt) {
        return new ServerEntity(world, serverBolt, McFixtures.everyTick(), false, new ServerEntity.Synchronizer() {
            @Override public void sendToTrackingPlayers(Packet<? super ClientGamePacketListener> packet) {}
            @Override public void sendToTrackingPlayersAndSelf(Packet<? super ClientGamePacketListener> packet) {}
            @Override public void sendToTrackingPlayersFiltered(Packet<? super ClientGamePacketListener> packet,
                    Predicate<ServerPlayer> filter) {}
        });
    }

    static LightningBolt receive(ServerLevel world, ClientboundAddEntityPacket packet) {
        if (packet.getType() != EntityTypes.LIGHTNING_BOLT) throw new AssertionError("Unexpected entity type");
        return new LightningBolt(EntityTypes.LIGHTNING_BOLT, world);
    }
}
