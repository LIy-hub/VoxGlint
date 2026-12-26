package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.BufferBuilder.DrawState;
import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.blaze3d.vertex.VertexFormat;
import com.mojang.blaze3d.vertex.VertexFormatElement;
import net.minecraft.client.renderer.RenderType;
import net.minecraft.core.Direction;
import net.minecraft.world.level.BlockAndTintGetter;

final class McLayers {
    private McLayers() {}
    static final int COUNT = RenderType.chunkBufferLayers().size();
    static int index(RenderType layer) { return RenderType.chunkBufferLayers().indexOf(layer); }
    static boolean translucent(RenderType layer) { return layer == RenderType.translucent() || layer == RenderType.tripwire(); }
    static boolean cutout(RenderType layer) { return layer == RenderType.cutout() || layer == RenderType.cutoutMipped(); }
    static boolean quads(DrawState state) { return state.mode() == VertexFormat.Mode.QUADS; }
    static boolean shortIndices(DrawState state) { return state.indexType() == VertexFormat.IndexType.SHORT; }
    static float upShade(BlockAndTintGetter level) { return level.getShade(Direction.UP, true); }
    static int position(DrawState s) { return offset(s, DefaultVertexFormat.ELEMENT_POSITION); }
    static int uv(DrawState s) { return offset(s, DefaultVertexFormat.ELEMENT_UV0); }
    static int light(DrawState s) { return offset(s, DefaultVertexFormat.ELEMENT_UV2); }
    static int color(DrawState s) { return offset(s, DefaultVertexFormat.ELEMENT_COLOR); }

    private static int offset(DrawState state, VertexFormatElement field) {
        int bytes = 0;
        for (var element : state.format().getElements()) {
            if (field.equals(element)) return bytes;
            bytes += element.getByteSize();
        }
        throw new IllegalArgumentException("Missing terrain attribute " + field + " in " + state.format());
    }
}
