package dev.minecraftue.bridge;

import com.mojang.blaze3d.buffers.GpuBuffer;
import com.mojang.blaze3d.buffers.GpuFence;
import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vulkan.VulkanGpuTexture;

import java.nio.ByteBuffer;
import java.util.Optional;
import java.util.function.Consumer;

final class McGpu {
    private McGpu() {}

    static String backend() {
        var device = RenderSystem.tryGetDevice();
        return device == null ? null : device.getDeviceInfo().backendName();
    }
    static Fence fence() { return new Fence(RenderSystem.getDevice().createCommandEncoder().createFence()); }
    record Fence(GpuFence fence) implements AutoCloseable {
        boolean ready() { return fence.awaitCompletion(0); }
        public void close() { fence.close(); }
    }

    static int texture(RenderTarget target) {
        return McReadback.glId(target.getColorTexture());
    }
    static Optional<HudInterop> vulkanInterop(RenderTarget target) {
        return target.getColorTexture() instanceof VulkanGpuTexture vk ? Optional.of(new VulkanHudInterop(vk)) : Optional.empty();
    }

    static final class Readback implements HudReadback {
        private GpuBuffer buffer;
        private boolean pending;
        private boolean retiring;

        public void request(RenderTarget target, Consumer<ByteBuffer> consume) {
            var device = RenderSystem.getDevice();
            int size = target.width * target.height * 4;
            if (buffer == null || buffer.size() != size) {
                release();
                buffer = device.createBuffer(() -> "Minecraft UE bridge GUI readback",
                        GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, size);
            }
            retiring = false;
            pending = true;
            McReadback.read(device.createCommandEncoder(), target.getColorTexture(), buffer, 0, () -> {
                try {
                    if (retiring || buffer.isClosed()) return;
                    try (var mapped = buffer.map(true, false)) {
                        consume.accept(mapped.data());
                    }
                } finally {
                    pending = false;
                    if (retiring) release();
                }
            }, 0);
        }

        public boolean pollPending() { return pending; }
        public void release() {
            if (pending) retiring = true;
            else if (buffer != null) {
                buffer.close();
                buffer = null;
            }
        }
    }
}
