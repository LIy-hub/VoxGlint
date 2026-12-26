package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.vertex.PoseStack;
import net.minecraft.client.renderer.ScreenEffectRenderer;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.world.entity.player.Player;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.level.block.state.BlockState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;
import org.spongepowered.asm.mixin.gen.Invoker;

@Mixin(ScreenEffectRenderer.class)
public interface ScreenEffectRendererAccessor {
    @Accessor("itemActivationItem")
    ItemStack minecraftUe$getItemActivationItem();

    @Accessor("itemActivationTicks")
    int minecraftUe$getItemActivationTicks();

    @Invoker("renderItemActivationAnimation")
    void minecraftUe$renderItemActivationAnimation(PoseStack poseStack, float partialTicks, SubmitNodeCollector submits);

    @Invoker("getViewBlockingState")
    static BlockState minecraftUe$getViewBlockingState(Player player) {
        throw new AssertionError();
    }
}
