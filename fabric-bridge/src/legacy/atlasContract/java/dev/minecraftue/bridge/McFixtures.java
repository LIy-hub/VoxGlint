package dev.minecraftue.bridge;

import net.minecraft.core.HolderLookup;
import net.minecraft.data.registries.VanillaRegistries;

final class McFixtures {
    static void verifyKeyboard() {
        var key = new McInput.Key(65, 30, 3);
        if (key.key() != 65 || key.scan() != 30 || McInput.modifiers(key.modifiers()) != 3
                || McInput.horizontal(1) != 1) throw new AssertionError("GLFW input");
    }
    static HolderLookup.Provider worldLookup() { return VanillaRegistries.createLookup(); }
}
