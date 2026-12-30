package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.QuadInstance;
import net.minecraft.util.ARGB;
import net.minecraft.world.level.material.Fluid;
import net.minecraft.world.level.material.FluidState;
import net.minecraft.world.level.material.Fluids;

final class McBlockShading {
    private McBlockShading() {}

    static int color(QuadInstance quad, int i) {
        return ARGB.scaleRGB(quad.getColor(), quad.getBrightness(i));
    }

    static boolean lava(FluidState state) { return state.is(Fluids.LAVA); }
    // In 26.4.1 the source and flowing states already share one registry entry.
    static Fluid fluidSource(Fluid type) { return type; }
    static boolean falling(FluidState state) { return state.isFalling(); }
}
