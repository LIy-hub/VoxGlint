package dev.minecraftue.bridge.mixin;

import com.mojang.renderpearl.backend.vulkan.VulkanBackend;
import com.mojang.renderpearl.backend.vulkan.VulkanPhysicalDevice;
import com.mojang.renderpearl.backend.vulkan.init.FeatureSet;
import org.lwjgl.system.Platform;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

import java.util.LinkedHashSet;

import static org.lwjgl.vulkan.KHRExternalMemoryWin32.VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME;
import static org.lwjgl.vulkan.KHRExternalSemaphoreWin32.VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME;

@Mixin(VulkanBackend.class)
abstract class VulkanHudDeviceMixin {
    @ModifyVariable(method = "createDevice(Lcom/mojang/renderpearl/backend/vulkan/init/FeatureSet;Lcom/mojang/renderpearl/backend/vulkan/VulkanPhysicalDevice;)Lorg/lwjgl/vulkan/VkDevice;",
            at = @At("HEAD"), argsOnly = true, ordinal = 0)
    private static FeatureSet minecraftUe$enableInterop(FeatureSet original,
            FeatureSet extensions, VulkanPhysicalDevice physical) {
        if (Platform.get() != Platform.WINDOWS || Boolean.getBoolean("minecraftue.cpuHud")
                || !physical.hasDeviceExtension(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME)
                || !physical.hasDeviceExtension(VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME)) {
            return original;
        }
        var result = new LinkedHashSet<>(original.extensions());
        result.add(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
        result.add(VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
        return new FeatureSet(original.name(), result, original.features(), original.condition());
    }
}
