package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.BridgeLatencyCapture;
import dev.minecraftue.bridge.WorldBridge;
import dev.minecraftue.bridge.diag.VoxGlintCommands;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientPacketListener;
import net.minecraft.network.protocol.game.ClientboundBlockChangedAckPacket;
import net.minecraft.network.protocol.game.ClientboundBlockUpdatePacket;
import net.minecraft.network.protocol.game.ClientboundPlayerPositionPacket;
import net.minecraft.network.protocol.game.ClientboundRespawnPacket;
import net.minecraft.network.protocol.game.ClientboundSectionBlocksUpdatePacket;
import net.minecraft.world.entity.RelativeMovement;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ClientPacketListener.class)
abstract class ClientPacketListenerMixin {
    @Inject(method = "handleBlockUpdate", at = @At("TAIL"))
    private void minecraftUe$timeServerBlock(ClientboundBlockUpdatePacket packet, CallbackInfo ci) {
        if (!BridgeLatencyCapture.isCapturing()) return;
        var level = Minecraft.getInstance().level;
        if (level != null) BridgeLatencyCapture.serverBlockState(packet.getPos().asLong(),
                level.getBlockState(packet.getPos()) == packet.getBlockState());
    }

    @Inject(method = "handleChunkBlocksUpdate", at = @At("TAIL"))
    private void minecraftUe$timeServerBlocks(ClientboundSectionBlocksUpdatePacket packet, CallbackInfo ci) {
        if (!BridgeLatencyCapture.isCapturing()) return;
        var level = Minecraft.getInstance().level;
        if (level != null) packet.runUpdates((pos, state) ->
                BridgeLatencyCapture.serverBlockState(pos.asLong(), level.getBlockState(pos) == state));
    }

    @Inject(method = "handleBlockChangedAck", at = @At("TAIL"))
    private void minecraftUe$timeServerBlockAck(ClientboundBlockChangedAckPacket packet, CallbackInfo ci) {
        BridgeLatencyCapture.serverBlockAcknowledged(packet.sequence());
    }

    @Inject(method = "sendCommand", at = @At("HEAD"), cancellable = true)
    private void minecraftUe$localCommand(String command, CallbackInfo ci) {
        if (VoxGlintCommands.handle(command)) {
            ci.cancel();
        }
    }

    @Inject(method = "handleMovePlayer", at = @At("TAIL"))
    private void minecraftUe$onServerMovePlayer(ClientboundPlayerPositionPacket packet, CallbackInfo ci) {
        var relatives = packet.getRelativeArguments();
        boolean forcedLook = !relatives.contains(RelativeMovement.Y_ROT) || !relatives.contains(RelativeMovement.X_ROT)
                || packet.getYRot() != 0 || packet.getXRot() != 0;
        if (forcedLook) {
            WorldBridge.INSTANCE.onServerForcedLook(Minecraft.getInstance());
        } else {
            WorldBridge.INSTANCE.onServerPositionSync(Minecraft.getInstance());
        }
    }

    @Inject(method = "handleRespawn", at = @At("TAIL"))
    private void minecraftUe$onServerRespawn(ClientboundRespawnPacket packet, CallbackInfo ci) {
        WorldBridge.INSTANCE.onServerRespawn(Minecraft.getInstance());
    }
}
