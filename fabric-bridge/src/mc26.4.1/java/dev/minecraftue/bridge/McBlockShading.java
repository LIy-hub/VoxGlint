package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.QuadInstance;
import net.minecraft.util.ARGB;
import net.minecraft.world.level.material.FluidState;
import net.minecraft.world.level.material.Fluids;

final class McBlockShading {
    private McBlockShading() {}

    static int color(QuadInstance quad, int i) {
        return ARGB.scaleRGB(quad.getColor(), quad.getBrightness(i));
    }

    static boolean lava(FluidState state) { return state.is(Fluids.LAVA); }
    static boolean falling(FluidState state) { return state.isFalling(); }
}
