package dev.minecraftue.bridge;

import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.level.block.AbstractGlassBlock;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.TorchBlock;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.Property;

final class McBlocks {
    private McBlocks() {}

    static boolean torch(Block block) { return block instanceof TorchBlock; }
    static boolean transparent(Block block) { return block instanceof AbstractGlassBlock; }

    static int heldEmission(ItemStack stack, BlockItem item) {
        var state = item.getBlock().defaultBlockState();
        var properties = stack.getTagElement(BlockItem.BLOCK_STATE_TAG);
        if (properties != null) {
            for (String key : properties.getAllKeys()) {
                var property = item.getBlock().getStateDefinition().getProperty(key);
                if (property != null) state = apply(state, property, properties.get(key).getAsString());
            }
        }
        return state.getLightEmission();
    }

    private static <T extends Comparable<T>> BlockState apply(BlockState state, Property<T> property, String value) {
        return property.getValue(value).map(parsed -> state.setValue(property, parsed)).orElse(state);
    }
}
