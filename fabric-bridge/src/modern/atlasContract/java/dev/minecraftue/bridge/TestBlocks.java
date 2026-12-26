package dev.minecraftue.bridge;

import net.minecraft.world.level.BlockGetter;

/** Vanilla block fixtures share the overworld build limits. */
interface TestBlocks extends BlockGetter {
    @Override default int getMinY() { return -64; }
}
