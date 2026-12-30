package dev.minecraftue.bridge;

import com.google.gson.JsonObject;

import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

/** Schema and capability resolution before registry binding. Never retain JSON on workers. */
final class FluidProfileConfig {
    private FluidProfileConfig() {}

    record Resolved(FluidRuns.Profile profile, boolean requestedProxy, boolean downgraded) {}

    static Resolved resolve(Map<String, JsonObject> definitions, String id, boolean appearance) {
        var o = resolveDefinition(definitions, id, new HashSet<>());
        var profile = parse(id, o);
        if (profile.custom() && !appearance) {
            // Schema 1 carries the original tint and the same quantized motion byte.
            var legacy = new FluidRuns.Profile(id, profile.family(), color(o, "tint", 0xffffff), profile.motion());
            return new Resolved(legacy, false, true);
        }
        return new Resolved(profile, profile.custom() && o.has("blockProxy") && o.get("blockProxy").getAsBoolean(), false);
    }

    static void applyOverrides(Map<String, JsonObject> definitions, JsonObject overrides) {
        if (overrides.size() == 0) return;
        var candidate = new HashMap<>(definitions);
        for (var entry : overrides.entrySet())
            overlay(candidate, entry.getKey(), entry.getValue().getAsJsonObject());
        // A bad pack chain must not veto an unrelated player rollback. Validate the
        // overrides themselves and also reject newly broken descendants (depth > 8).
        for (var id : candidate.keySet()) {
            try {
                resolveDefinition(candidate, id, new HashSet<>());
            } catch (IllegalArgumentException invalid) {
                if (overrides.has(id)) throw invalid;
                try {
                    resolveDefinition(definitions, id, new HashSet<>());
                } catch (IllegalArgumentException alreadyBroken) {
                    continue; // Reported per entry by FluidProfiles when binding the pack.
                }
                throw invalid;
            }
        }
        definitions.putAll(candidate);
    }

    static void overlay(Map<String,JsonObject> all, String id, JsonObject value) {
        parse(id,value);
        var merged = all.containsKey(id) ? all.get(id).deepCopy() : new JsonObject();
        value.entrySet().forEach(e -> merged.add(e.getKey(),e.getValue()));
        all.put(id,merged);
    }

    static JsonObject resolveDefinition(Map<String,JsonObject> all, String id, Set<String> visiting) {
        if (visiting.size() >= 8 || !visiting.add(id)) throw new IllegalArgumentException("cycle or depth > 8 at " + id);
        var o = all.get(id);
        if (o == null) throw new IllegalArgumentException("missing parent " + id);
        if (!o.has("extends")) return o;
        var merged = resolveDefinition(all,o.get("extends").getAsString(),visiting).deepCopy();
        // Opting into synthetic geometry must always be explicit on the concrete block.
        merged.remove("blockProxy");
        o.entrySet().forEach(e -> merged.add(e.getKey(),e.getValue()));
        return merged;
    }

    static FluidRuns.Profile parse(String id, JsonObject o) {
        if (!FluidRuns.validId(id) || !Set.of("schema","id","family","tint","motion","enhanced","extends",
                "absorptionPerMeter","scatteringPerMeter","roughness","reflection","tier","emission","fog","blockProxy").containsAll(o.keySet())
                || !o.has("schema") || !o.getAsJsonPrimitive("schema").isNumber() || o.get("schema").getAsDouble() != 1
                || !o.has("id") || !id.equals(o.getAsJsonPrimitive("id").getAsString()))
            throw new IllegalArgumentException("schema, id or field");
        if (o.has("extends") && !FluidRuns.validId(o.getAsJsonPrimitive("extends").getAsString()))
            throw new IllegalArgumentException("invalid parent");
        int family = !o.has("family") ? 0 : switch (o.getAsJsonPrimitive("family").getAsString()) {
            case "legacy" -> 0;
            case "captured" -> 1;
            case "dielectric" -> 2;
            case "molten" -> 3;
            default -> throw new IllegalArgumentException("family");
        };
        if (o.has("enhanced")) {
            if (!o.getAsJsonPrimitive("enhanced").isBoolean()) throw new IllegalArgumentException("enhanced");
            if (!o.get("enhanced").getAsBoolean()) family = 1;
        }
        if (o.has("blockProxy") && !o.getAsJsonPrimitive("blockProxy").isBoolean()) throw new IllegalArgumentException("blockProxy");
        int tint = color(o,"tint",0xffffff);
        int fog = color(o,"fog",tint);
        int motion = quant(scalar(o,"motion",1,1),255);
        double reflection = scalar(o,"reflection",1,1);
        double roughness = scalar(o,"roughness",0,0.56);
        double emission = scalar(o,"emission",1,1.5);
        String tier = o.has("tier") ? o.getAsJsonPrimitive("tier").getAsString() : "high";
        if (!tier.equals("high") && !tier.equals("low")) throw new IllegalArgumentException("tier");
        double[] absorption = triple(o,"absorptionPerMeter",5.54);
        double[] scatter = triple(o,"scatteringPerMeter",0.2);
        // A player rollback must not multiply the captured texture by an inherited
        // enhancement tint (or by the transmission encoded for an incompatible tag).
        if (o.has("enhanced") && !o.get("enhanced").getAsBoolean())
            return new FluidRuns.Profile(id, 1, 0xffffff, 255);
        if (family < 2 || o.keySet().stream().noneMatch(k -> APPEARANCE.contains(k)))
            return new FluidRuns.Profile(id,family,tint,motion);
        int settings = quant(reflection,7) << 12;
        if (family == 2) {
            int transmission = 0;
            for (int i=0;i<3;i++) {
                double v = ((tint >> (16-8*i)) & 255) / 255.0;
                double tr = absorption == null ? 0.015 + 0.83*v*v : Math.exp(-absorption[i]);
                double s = scatter == null ? 0.035*v*v : scatter[i];
                transmission |= quant(tr,255) << (16-8*i);
                settings |= quant(Math.sqrt(s/0.2),7) << (3*i);
            }
            tint = transmission;
            settings |= quant(roughness/0.56,7) << 9;
        } else {
            settings |= 2048 | quant(emission/1.5,3) << 9;
            for (int i=0;i<3;i++) settings |= quant((tint >> (16-8*i) & 255) / 255.0,7) << (3*i);
        }
        if (tier.equals("low")) settings |= 32768;
        return new FluidRuns.Profile(id,family,tint,motion,settings,fog);
    }

    private static final Set<String> APPEARANCE = Set.of("tint","fog","absorptionPerMeter","scatteringPerMeter",
            "reflection","roughness","tier","emission","blockProxy");

    private static int quant(double v,int levels) { return (int)Math.round(v*levels); }

    private static int color(JsonObject o,String key,int fallback) {
        if (!o.has(key)) return fallback;
        var item=o.getAsJsonPrimitive(key);
        if (!item.isString() || !item.getAsString().matches("[a-fA-F0-9]{6}")) throw new IllegalArgumentException(key);
        return Integer.parseInt(item.getAsString(),16);
    }

    private static double scalar(JsonObject o,String key,double fallback,double max) {
        if (!o.has(key)) return fallback;
        var item=o.getAsJsonPrimitive(key);
        if (!item.isNumber()) throw new IllegalArgumentException(key);
        double v=item.getAsDouble();
        if (!(v >= 0 && v <= max)) throw new IllegalArgumentException(key);
        return v;
    }

    private static double[] triple(JsonObject o,String key,double max) {
        if (!o.has(key)) return null;
        if (!o.get(key).isJsonArray() || o.getAsJsonArray(key).size()!=3) throw new IllegalArgumentException(key);
        double[] values=new double[3];
        for (int i=0;i<3;i++) {
            var item=o.getAsJsonArray(key).get(i).getAsJsonPrimitive();
            if (!item.isNumber()) throw new IllegalArgumentException(key);
            values[i]=item.getAsDouble();
            if (!(values[i]>=0 && values[i]<=max)) throw new IllegalArgumentException(key);
        }
        return values;
    }
}
