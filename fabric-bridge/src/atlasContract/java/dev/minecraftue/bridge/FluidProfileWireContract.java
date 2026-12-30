package dev.minecraftue.bridge;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;

/** JDK + Gson only. Uses the production parser, profile directory and message 37 encoder. */
final class FluidProfileWireContract {
    private static final int WATER = BridgeWire.WATER;
    private static final int FACES = 100;

    public static void main(String[] args) throws IOException {
        verify();
        bundled(JsonParser.parseString(Files.readString(Path.of(args[0]))).getAsJsonObject());
        System.out.println("registered,visible,domains,profileBytes,gridBytes,encoding");
        var tiles = new HashMap<Integer, ByteBuffer>();
        for (int n : new int[]{1, 10, 100}) {
            for (int visible : n == 1 ? new int[]{0, 1} : new int[]{0, 1, n}) {
                if (visible == 0) measure(n, 0, 0, tiles);
                else {
                    measure(n, visible, 1, tiles);
                    measure(n, visible, 2, tiles);
                }
            }
        }
        System.out.println("PASS fluid profile contracts");
    }

    static void verify() {
        overrides();
        delayedRebuild();
        noDemand();
        for (boolean appearance : new boolean[]{false, true}) {
            for (double ratio : new double[]{0, 0.25, 0.5, 1}) {
                var o = water("lab:test", ratio);
                o.addProperty("tint", "e0b052");
                o.addProperty("blockProxy", true);
                var result = FluidProfileConfig.resolve(Map.of("lab:test", o), "lab:test", appearance);
                check(result.downgraded() != appearance && result.requestedProxy() == appearance, "capabilities");
                var p = result.profile();
                check(p.custom() == appearance && (appearance || p.tint() == 0xe0b052), "legacy tint");
                check(p.motion() == Math.round(ratio * 255), "motion quantization");
                encode(new FluidRuns.Profile[]{p});
            }
        }
    }

    private static JsonObject water(String id, double motion) {
        var o = new JsonObject();
        o.addProperty("schema", 1);
        o.addProperty("id", id);
        o.addProperty("family", "dielectric");
        o.addProperty("motion", motion);
        return o;
    }

    private static void noDemand() {
        var selected = new FluidRuns(1);
        var profile = FluidProfileConfig.parse("lab:hidden", water("lab:hidden", 1));
        selected.select(0, 0, profile, WATER);
        selected.select(0, 1, null, WATER);
        // The profiled source was culled. Its presence cannot allocate a wire directory.
        selected.emit(0, 1, WATER, 0);
        var base = BridgeWire.frame(BridgeWire.SECTION_MESH, BridgeWire.SECTION_HEADER_BYTES
                + BridgeWire.SECTION_QUAD_BYTES + BridgeWire.SECTION_WATER_HEADER_BYTES + BridgeWire.WATER_FACE_BYTES);
        base.putInt(17 + 4 * WATER, 4).putInt(5 + BridgeWire.SECTION_HEADER_BYTES + BridgeWire.SECTION_QUAD_BYTES, 1).rewind();
        check(selected.finish(base, BridgeWire.SECTION_HEADER_BYTES + BridgeWire.SECTION_QUAD_BYTES, 0,
                BridgeWire.MAX_SECTION_FRAME_BYTES) == base, "culled profile extended the section");
    }

    private static void overrides() {
        var packs = new HashMap<String, JsonObject>();
        var bad = water("lab:broken", 1);
        bad.addProperty("extends", "lab:missing");
        FluidProfileConfig.overlay(packs, "lab:broken", bad);
        for (int i = 0; i < 8; ++i) {
            var child = water("lab:c" + i, 1);
            if (i > 0) child.addProperty("extends", "lab:c" + (i - 1));
            FluidProfileConfig.overlay(packs, "lab:c" + i, child);
        }
        var rollback = water("lab:c0", 0.3);
        rollback.addProperty("enhanced", false);
        var user = new JsonObject();
        user.add("lab:c0", rollback);
        // Negative control: reproduce the former all-pack validation loop on the
        // same candidate. Its failure would discard the unrelated player rollback.
        var candidate = new HashMap<>(packs);
        FluidProfileConfig.overlay(candidate, "lab:c0", rollback);
        try {
            for (var id : candidate.keySet())
                FluidProfileConfig.resolveDefinition(candidate, id, new HashSet<>());
            throw new AssertionError("negative control did not encounter the bad pack entry");
        } catch (IllegalArgumentException expected) {
            check(expected.getMessage().equals("missing parent lab:missing"), "unexpected bad pack failure");
        }
        FluidProfileConfig.applyOverrides(packs, user);
        check(FluidProfileConfig.resolve(packs, "lab:c7", true).profile().family() == 1, "isolated rollback");
        var retained = Map.copyOf(packs);
        rollback.addProperty("enhanced", true);
        for (String parent : new String[]{"lab:missing", "lab:c1", "lab:extra"}) {
            user.add("lab:extra", water("lab:extra", 0.1));
            rollback.addProperty("extends", parent);
            try {
                FluidProfileConfig.applyOverrides(packs, user);
                throw new AssertionError("accepted invalid parent " + parent);
            } catch (IllegalArgumentException expected) {
                check(retained.equals(packs), "partial override leaked");
            }
        }
    }

    private static void delayedRebuild() {
        var jobs = new FluidRuns[20];
        var packs = new HashMap<String, JsonObject>();
        for (int i = 0; i < jobs.length; ++i) {
            FluidProfileConfig.overlay(packs, "lab:river", water("lab:river", i / 20.0));
            var p = FluidProfileConfig.resolve(packs, "lab:river", true).profile();
            jobs[i] = new FluidRuns(1);
            jobs[i].select(0, 0, p, WATER);
        }
        packs.clear();
        // Finish in reverse after the entire input catalog has gone away.
        for (int i = jobs.length - 1; i >= 0; --i) {
            var p = new FluidRuns.Profile("lab:river", 2, 0xffffff, (int)Math.round(i / 20.0 * 255));
            finish(jobs[i], new FluidRuns.Profile[]{p});
        }
    }

    private static void bundled(JsonObject defaults) {
        var packs = new HashMap<String, JsonObject>();
        defaults.entrySet().forEach(e -> FluidProfileConfig.overlay(packs, e.getKey(), e.getValue().getAsJsonObject()));
        var resolved = new HashMap<String, FluidProfileConfig.Resolved>();
        for (var id : packs.keySet()) resolved.put(id, FluidProfileConfig.resolve(packs, id, true));
        var honey = resolved.get("create:honey").profile();
        var flowing = resolved.get("create:flowing_honey").profile();
        var blood = resolved.get("biomesoplenty:blood").profile();
        var steel = resolved.get("createbigcannons:molten_steel").profile();
        check(!honey.id().equals(flowing.id()) && honey.tint() == flowing.tint()
                && honey.motion() == 46 && flowing.motion() == 46, "source and flowing identities");
        check(blood.motion() == 135 && blood.family() == 2 && steel.family() == 3 && steel.motion() == 89,
                "mixed optical families");
        check(resolved.get("biomesoplenty:liquid_null").profile().family() == 1, "captured");
        var oil = resolved.get("modern_industrialization:crude_oil");
        check(oil.requestedProxy() && !FluidProfileConfig.resolve(packs, oil.profile().id(), false).requestedProxy(),
                "static proxy capability");
        var child = water("lab:other", 1);
        child.addProperty("extends", oil.profile().id());
        FluidProfileConfig.overlay(packs, "lab:other", child);
        check(!FluidProfileConfig.resolve(packs, "lab:other", true).requestedProxy(), "inherited proxy");
        encode(new FluidRuns.Profile[]{honey, flowing, blood, oil.profile()});
    }

    private static void measure(int registered, int visible, int domains, Map<Integer, ByteBuffer> tiles) {
        var definitions = new HashMap<String, JsonObject>();
        var catalog = new FluidRuns.Profile[registered];
        for (int i = 0; i < registered; ++i) {
            String id = "lab:f" + (100 + i);
            var o = water(id, 0.5);
            o.addProperty("tint", "abcdef");
            FluidProfileConfig.overlay(definitions, id, o);
            catalog[i] = FluidProfileConfig.resolve(definitions, id, true).profile();
        }
        var faces = new FluidRuns.Profile[FACES];
        // Assign IDs cyclically. The visible group/layer geometry is held fixed independently.
        if (visible != 0) for (int i = 0; i < faces.length; ++i) faces[i] = catalog[i % visible];
        var result = encode(faces);
        int bytes = visible == 0 ? 0 : result.getInt(result.limit() - 4);
        int expected = visible == 0 ? 0 : 16 + visible * 16 + (visible == 1 ? 12 : FACES * 2);
        check(bytes == expected, "profile bytes " + bytes);
        String encoding = visible == 0 ? "none" : result.getInt(result.limit() - 12) < 0 ? "dense" : "runs";

        // Synthetic topology: one 10x10 pool or two overlapping 10x5 pools.
        // Dry tiles are explicitly encoded too; the sender may suppress unchanged tiles.
        var columns = new WaterGridColumn[256];
        Arrays.fill(columns, WaterGridColumn.DRY);
        var keys = new HashSet<Integer>();
        int flags = WaterGridColumn.KNOWN | WaterGridColumn.PRESENT;
        if (domains != 0) {
            int rows = 10 / domains;
            for (int z = 0; z < rows; ++z) for (int x = 0; x < 10; ++x) {
                int open = (x > 0 ? 1 : 0) | (x < 9 ? 2 : 0) | (z > 0 ? 4 : 0) | (z < rows - 1 ? 8 : 0);
                var c = new WaterGridColumn(flags | 12, 1, open, 0, 0, 0, false);
                if (domains == 2) c = c.withLower(flags | 6, 2, open);
                columns[z * 16 + x] = c;
                keys.add(c.group());
                if (c.lower() != 0) keys.add(c.lowerGroup());
            }
        }
        var grid = WaterGridColumn.frame(1, 0, 0, columns, true);
        int base = 5 + BridgeWire.CHUNK_WATER_GRID_BYTES;
        int extra = switch (domains) { case 0 -> 0; case 1 -> 404; default -> 604; };
        check(grid.remaining() == base + extra && keys.size() == domains, "grid bytes or groups");
        var previous = tiles.putIfAbsent(domains, grid);
        check(previous == null || previous.equals(grid), "appearance IDs changed a topology byte");
        System.out.printf("%d,%d,%d,%d,%d,%s%n", registered, visible, domains, bytes, grid.remaining(), encoding);
    }

    private static ByteBuffer encode(FluidRuns.Profile[] faces) {
        var runs = new FluidRuns(1);
        for (int i = 0; i < faces.length; ++i) runs.select(0, i, faces[i], WATER);
        return finish(runs, faces);
    }

    private static ByteBuffer finish(FluidRuns runs, FluidRuns.Profile[] faces) {
        int geometry = BridgeWire.SECTION_HEADER_BYTES + BridgeWire.SECTION_QUAD_BYTES * faces.length;
        int payload = geometry + BridgeWire.SECTION_WATER_HEADER_BYTES + BridgeWire.WATER_FACE_BYTES * faces.length;
        var frame = BridgeWire.frame(BridgeWire.SECTION_MESH, payload);
        frame.putInt(17 + WATER * 4, faces.length * 4).putInt(5 + geometry, faces.length);
        int strength = 5 + geometry + BridgeWire.SECTION_WATER_HEADER_BYTES + 4;
        frame.put(strength, (byte)240).put(strength + 1, (byte)120).rewind();
        for (int i = 0; i < faces.length; ++i) runs.emit(0, i, WATER, i);
        var out = runs.finish(frame, geometry, 0, BridgeWire.MAX_SECTION_FRAME_BYTES);
        check(out != null && out.getInt(0) == out.remaining() - 4, "wire length");
        check(out.get(strength) == (byte)240 && out.get(strength + 1) == (byte)120, "pre-scaled motion");
        if (faces[0] == null) {
            check(out == frame, "unprofiled frame copied or extended");
            return out;
        }
        var directory = Arrays.stream(faces).distinct().toList();
        int footer = out.limit() - 16;
        check(out.getShort(footer) == (directory.stream().anyMatch(FluidRuns.Profile::custom) ? 2 : 1)
                && out.getShort(footer + 2) == directory.size(), "schema or identity count");
        var in = out.duplicate().position(frame.limit());
        for (var p : directory) {
            byte[] id = new byte[Byte.toUnsignedInt(in.get())];
            in.get(id);
            check(p.id().equals(new String(id, StandardCharsets.US_ASCII)), "directory identity");
            int flags = in.getInt();
            check((flags < 0) == p.custom() && ((flags >>> 24) & 127) == p.family()
                    && (flags & 0xffffff) == p.tint() && Byte.toUnsignedInt(in.get()) == p.motion(), "directory fields");
            if (p.custom()) check(Short.toUnsignedInt(in.getShort()) == p.options(), "optics");
        }
        int records = out.getInt(footer + 4);
        if (records < 0) {
            check((records & Integer.MAX_VALUE) == faces.length, "dense size");
            for (var face : faces) {
                int entry = Short.toUnsignedInt(in.getShort());
                check((entry & 7) == WATER && directory.get((entry >>> 3) - 1).equals(face), "dense binding");
            }
        } else {
            int next = 0;
            for (int i = 0; i < records; ++i) {
                check(in.get() == WATER && in.get() == WATER, "range layer");
                var p = directory.get(Short.toUnsignedInt(in.getShort()));
                check(in.getInt() == next, "range offset");
                for (int count = in.getInt(); count > 0; --count) check(p.equals(faces[next++]), "range binding");
            }
            check(next == faces.length, "range coverage");
        }
        check(in.position() == footer, "unexpected trailing data");
        return out;
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
