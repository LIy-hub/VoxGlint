package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.client.color.block.BlockTintSources;
import net.minecraft.core.BlockPos;

import java.util.List;
import java.util.Set;

record McTint(int kind, int rgb) {
    static McTint resolve(Minecraft minecraft, BlockState state, int index, boolean water, boolean leaves, boolean vegetation) {
        int tintKind = water ? 3 : 0;
        int fixedTint = 0xffffff;
        var tints = minecraft.getBlockColors().getTintSources(state);
        if (index < tints.size()) {
            var source = tints.get(index);
            var type = source.getClass();
            if (water) tintKind = 3;
            else if (FOLIAGE_TINTS.contains(type)) tintKind = 2;
            else if (GRASS_TINTS.contains(type)) tintKind = 1;
            else if (isWorldTint(type) && leaves) tintKind = 2;
            else if (isWorldTint(type) && vegetation) tintKind = 1;
            else fixedTint = source.color(state) & 0xffffff;
        }
        return new McTint(tintKind, fixedTint);
    }

    private static final Set<Class<?>> GRASS_TINTS = Set.copyOf(List.of(
            BlockTintSources.grass().getClass(), BlockTintSources.grassBlock().getClass(),
            BlockTintSources.doubleTallGrass().getClass(), BlockTintSources.sugarCane().getClass()));
    private static final Set<Class<?>> FOLIAGE_TINTS = Set.copyOf(List.of(
            BlockTintSources.foliage().getClass(), BlockTintSources.dryFoliage().getClass()));

    private static boolean isWorldTint(Class<?> type) {
        try {
            return type.getMethod("colorInWorld", BlockState.class,
                            net.minecraft.client.renderer.block.BlockAndTintGetter.class, BlockPos.class)
                    .getDeclaringClass() != net.minecraft.client.color.block.BlockTintSource.class;
        } catch (NoSuchMethodException impossible) {
            throw new IllegalStateException(impossible);
        }
    }
}
