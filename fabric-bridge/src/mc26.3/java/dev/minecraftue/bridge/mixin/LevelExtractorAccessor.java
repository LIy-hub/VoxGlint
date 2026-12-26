package dev.minecraftue.bridge.mixin;

import net.minecraft.client.Camera;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.client.renderer.culling.Frustum;
import net.minecraft.client.renderer.extract.LevelExtractor;
import net.minecraft.client.renderer.state.level.PlayerRenderState;
import net.minecraft.world.level.block.state.BlockState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Invoker;

@Mixin(LevelExtractor.class)
public interface LevelExtractorAccessor {
    @Invoker("extractPlayerState")
    void minecraftUe$extractPlayer(Camera camera, DeltaTracker delta, float partialTick, PlayerRenderState player);

    @Invoker("getViewBlockingState")
    static BlockState minecraftUe$blocking(LocalPlayer player, Frustum frustum) { throw new AssertionError(); }
}
