package fluidqa;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.CompletableFuture;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;

/** Test-only 1.20.1 intermediary entry point, compiled into the isolated game. */
public final class FluidReloadProbe implements ClientModInitializer {
    private CompletableFuture<Void> pending;
    private int next = 1;

    @Override public void onInitializeClient() {
        ClientTickEvents.END_CLIENT_TICK.register(client -> {
            if (client.field_1687 == null || next > 20) return;
            Path request = Path.of("reload-" + next + ".request");
            try {
                if (pending != null) {
                    if (!pending.isDone()) return;
                    pending.join();
                    Files.createFile(Path.of("reload-" + next + ".done"));
                    ++next;
                    pending = null;
                } else if (Files.deleteIfExists(request)) {
                    // Minecraft.reloadResourcePacks() on the client thread.
                    pending = client.method_1521();
                }
            } catch (IOException ex) {
                throw new UncheckedIOException(ex);
            }
        });
    }
}
