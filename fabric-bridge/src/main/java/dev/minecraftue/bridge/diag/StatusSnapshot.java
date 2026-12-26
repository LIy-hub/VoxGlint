package dev.minecraftue.bridge.diag;

import dev.minecraftue.bridge.translator.TranslatorHost;

import java.util.LinkedHashMap;
import java.util.Map;

public record StatusSnapshot(Map<String, Object> bridge, MotionSmoothnessProbe.Summary motion) {
    public String summary() {
        return "Protocol " + bridge.get("protocol") + " capabilities " + bridge.get("capabilitiesHex")
                + " · HUD " + bridge.get("hud") + " · atlas scaleShift " + bridge.get("atlasScaleShift")
                + " · motion " + motion.frames() + " frames, linear/angle CV "
                + String.format(java.util.Locale.ROOT, "%.1f%% / %.1f%%", motion.linearCvPercent(), motion.angularCvPercent())
                + ", reversals " + motion.reversals();
    }

    public static Map<String, Object> claims(TranslatorHost host) {
        Map<String, Object> byTranslator = new LinkedHashMap<>();
        host.claimDeclarations().forEach((id, declarations) -> byTranslator.put(id,
                declarations.stream().map(item -> JsonWriter.object("kind", item.kind(), "type", item.type(),
                        "priority", item.priority(), "order", item.order())).toList()));
        return byTranslator;
    }
}
