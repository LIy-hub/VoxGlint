package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.QuadInstance;
import net.minecraft.world.level.material.FlowingFluid;
import net.minecraft.world.level.material.Fluid;
import net.minecraft.world.level.material.FluidState;
import net.minecraft.world.level.material.Fluids;

final class McBlockShading {
    private McBlockShading() {}

    static int color(QuadInstance quad, int i) {
        return quad.getColor(i);
    }

    static boolean lava(FluidState state) { return state.getType().isSame(Fluids.LAVA); }

    static Fluid fluidSource(Fluid type) {
        return type instanceof FlowingFluid flowing ? flowing.getSource() : type;
    }

    static boolean falling(FluidState state) {
        return state.hasProperty(FlowingFluid.FALLING) && state.getValue(FlowingFluid.FALLING);
    }
}
