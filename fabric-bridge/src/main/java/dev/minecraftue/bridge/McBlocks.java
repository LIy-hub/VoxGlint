package dev.minecraftue.bridge;

import net.minecraft.core.component.DataComponents;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.item.component.BlockItemStateProperties;
import net.minecraft.world.level.block.BaseTorchBlock;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.TransparentBlock;

/** Game-specific block families and the item representation of a placed block's state. */
final class McBlocks {
    private McBlocks() {}

    static boolean torch(Block block) { return block instanceof BaseTorchBlock; }
    static boolean transparent(Block block) { return block instanceof TransparentBlock; }

    static int heldEmission(ItemStack stack, BlockItem item) {
        var properties = stack.getOrDefault(DataComponents.BLOCK_STATE, BlockItemStateProperties.EMPTY);
        return properties.apply(item.getBlock().defaultBlockState()).getLightEmission();
    }
}
