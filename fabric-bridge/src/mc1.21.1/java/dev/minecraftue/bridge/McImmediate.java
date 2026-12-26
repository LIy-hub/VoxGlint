package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.ByteBufferBuilder;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.VertexConsumer;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.MultiBufferSource;
import net.minecraft.client.renderer.RenderType;

import java.util.LinkedHashMap;

final class McImmediate {
    private McImmediate() {}

    static void hands(Minecraft client, float tick, PoseStack pose, MultiBufferSource target) {
        // ItemInHandRenderer requires BufferSource and calls endBatch on it. Keep the GUI's live batch isolated.
        try (var storage = new ByteBufferBuilder(256)) {
            var source = new MultiBufferSource.BufferSource(storage, new LinkedHashMap<>()) {
                @Override public VertexConsumer getBuffer(RenderType type) { return target.getBuffer(type); }
            };
            int light = client.getEntityRenderDispatcher().getPackedLightCoords(client.player, tick);
            client.gameRenderer.itemInHandRenderer.renderHandsWithItems(tick, pose, source, client.player, light);
        }
    }
}
