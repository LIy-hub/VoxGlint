package dev.minecraftue.bridge;

import com.google.gson.JsonObject;
import com.google.gson.JsonParseException;
import com.google.gson.JsonParser;
import com.mojang.logging.LogUtils;
import net.minecraft.client.Minecraft;
import net.minecraft.network.chat.Component;
import org.slf4j.Logger;

import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;

final class VoxGlintLanguage {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final JsonObject ENGLISH = read("en_us");
    private static final JsonObject CHINESE = read("zh_cn");

    private VoxGlintLanguage() {}

    static Component text(String id, Object... arguments) {
        boolean chinese = "zh_cn".equals(Minecraft.getInstance().getLanguageManager().getSelected());
        JsonObject strings = chinese && CHINESE.has(id) ? CHINESE : ENGLISH;
        String fallback = strings.has(id) ? strings.get(id).getAsString() : id;
        return Component.translatableWithFallback(id, fallback, arguments);
    }

    private static JsonObject read(String language) {
        // A client with only Fabric Loader may not expose mod resource packs to Minecraft.
        try (InputStream stream = VoxGlintLanguage.class.getResourceAsStream(
                "/assets/minecraft_ue_bridge/lang/" + language + ".json")) {
            if (stream != null) {
                return JsonParser.parseReader(new InputStreamReader(stream, StandardCharsets.UTF_8)).getAsJsonObject();
            }
        } catch (IOException | JsonParseException | IllegalStateException e) {
            LOGGER.warn("Could not load VoxGlint translations for {}", language, e);
        }
        return new JsonObject();
    }
}
