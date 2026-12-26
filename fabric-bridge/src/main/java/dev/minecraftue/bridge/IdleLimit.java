package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.client.Options;

/** Only available when vanilla tracks inactivity separately from minimization. */
interface IdleLimit {
    boolean enabled(Options options);
    void enable(Options options, boolean enabled);
    void input(Minecraft client);
}
