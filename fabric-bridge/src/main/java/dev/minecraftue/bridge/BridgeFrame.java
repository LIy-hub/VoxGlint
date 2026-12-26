package dev.minecraftue.bridge;

/** The decision is latched at the start of extraction, including during disconnect. */
public interface BridgeFrame {
    boolean minecraftUe$guiOnly();
}
