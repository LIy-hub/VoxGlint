package dev.minecraftue.bridge;

import java.io.IOException;
import java.util.function.BooleanSupplier;

/** Ordered existing profile writes and compensation. Not a new atomic multi-file protocol. */
final class SettingsRestoreTransaction {
    @FunctionalInterface
    interface IoAction { void run() throws IOException; }

    private SettingsRestoreTransaction() {}

    /** Undo previously committed writes in caller-specified reverse order, even if one undo fails. */
    static IOException compensate(IOException failure, IoAction... undo) {
        for (IoAction action : undo) {
            try {
                action.run();
            } catch (IOException restoreError) {
                if (restoreError != failure) failure.addSuppressed(restoreError);
            }
        }
        return failure;
    }

    static void save(IoAction saveGraphics, BooleanSupplier bridgeChanged, IoAction saveBridge,
                     IoAction restoreBridge, boolean hasQuality, IoAction saveQuality,
                     IoAction restoreGraphics) throws IOException {
        saveGraphics.run();
        boolean bridgeSaved = false;
        try {
            if (bridgeChanged.getAsBoolean()) {
                saveBridge.run();
                bridgeSaved = true;
            }
            if (hasQuality) saveQuality.run();
        } catch (IOException e) {
            if (bridgeSaved) {
                try {
                    restoreBridge.run();
                } catch (IOException restoreError) {
                    e.addSuppressed(restoreError);
                }
            }
            try {
                restoreGraphics.run();
            } catch (IOException restoreError) {
                e.addSuppressed(restoreError);
            }
            throw e;
        }
    }
}
