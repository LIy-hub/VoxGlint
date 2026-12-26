package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.BufferBuilder;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.VertexConsumer;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.MultiBufferSource;
import net.minecraft.client.renderer.RenderType;

import java.util.Map;

final class McImmediate {
    private McImmediate() {}

    // BufferSource requires a builder even though all draws go directly to the capture.
    // BufferBuilder has no close() on this release. Keep a single isolated render-thread allocation.
    private static final BufferBuilder HAND_BUFFER = new BufferBuilder(256);

    static void hands(Minecraft client, float tick, PoseStack pose, MultiBufferSource target) {
        var source = new MultiBufferSource.BufferSource(HAND_BUFFER, Map.of()) {
            @Override public VertexConsumer getBuffer(RenderType type) { return target.getBuffer(type); }
        };
        int light = client.getEntityRenderDispatcher().getPackedLightCoords(client.player, tick);
        client.gameRenderer.itemInHandRenderer.renderHandsWithItems(tick, pose, source, client.player, light);
    }
}
