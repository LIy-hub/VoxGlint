package dev.minecraftue.bridge;

import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.Modifier;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.HashSet;
import java.util.HexFormat;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.stream.Collectors;
import java.util.stream.IntStream;

final class ProtocolParityContract {
    private static final Pattern CONSTANT = Pattern.compile("^ {4}constexpr \\w+ (\\w+) =\\s*([^;]+);", Pattern.MULTILINE);
    private static final Pattern MESSAGE_ENUM = Pattern.compile("enum\\s+class\\s+EMessage\\s*:\\s*uint8\\s*\\{([^}]*)}");
    private static final Pattern MESSAGE_ENTRY = Pattern.compile("(\\w+)\\s*=\\s*(\\d+)");
    private static final Pattern CAPABILITY = Pattern.compile("1ull\\s*<<\\s*(\\d+)");
    private static final Set<Integer> RESERVED_MESSAGE_IDS = Set.of(4, 5, 7, 19, 22, 26);

    public static void main(String[] args) throws Exception {
        if (args.length != 2) throw new IllegalArgumentException("Expected BridgeWire.h and BridgeShmProtocol.h");
        String wire = readHeader(args[0]);
        String shm = readHeader(args[1]);
        int messages = checkMessages(wire);
        int caps = checkCapabilities(constants(shm));
        int wireValues = checkWireConstants(constants(wire));
        checkSharedMemory(shm);
        checkWave1Fixtures();
        checkWaterGrid();
        System.out.printf("Protocol parity passed: %d message IDs, %d capabilities, %d wire constants and SHM layout%n",
                messages, caps, wireValues);
    }

    private static String readHeader(String path) throws IOException {
        var header = Path.of(path);
        if (!header.isAbsolute()) throw new IllegalArgumentException("Header path must be absolute: " + path);
        return Files.readString(header).replaceAll("(?s)/\\*.*?\\*/", "").replaceAll("//[^\\r\\n]*", "");
    }

    private static int checkMessages(String wire) throws Exception {
        Matcher declaration = MESSAGE_ENUM.matcher(wire);
        require(declaration.find(), "Missing uint8 EMessage");
        Map<String, Long> cpp = new LinkedHashMap<>();
        for (String entry : declaration.group(1).split(",")) {
            if (entry.isBlank()) continue;
            Matcher matcher = MESSAGE_ENTRY.matcher(entry.strip());
            require(matcher.matches(), "Malformed EMessage entry: " + entry.strip());
            putUnique(cpp, javaName(matcher.group(1)), Long.parseLong(matcher.group(2)));
        }
        Map<String, Long> java = new LinkedHashMap<>();
        for (Field field : BridgeWire.class.getDeclaredFields()) {
            if (field.isAnnotationPresent(BridgeWire.MessageId.class)) {
                putUnique(java, field.getName(), field.getLong(null));
            }
        }
        checkInventory("EMessage", cpp, java, IntStream.rangeClosed(1, 63)
                .filter(id -> !RESERVED_MESSAGE_IDS.contains(id)).mapToLong(id -> id).boxed().collect(Collectors.toSet()));
        return cpp.size();
    }

    private static int checkCapabilities(Map<String, String> shm) throws Exception {
        Map<String, Long> cpp = new LinkedHashMap<>();
        for (var entry : shm.entrySet()) {
            if (!entry.getKey().startsWith("Cap")) continue;
            Matcher shift = CAPABILITY.matcher(entry.getValue().strip());
            require(shift.matches(), "Malformed capability: " + entry);
            int bit = Integer.parseInt(shift.group(1));
            require(bit >= 0 && bit <= 46 && bit != 37 && bit != 42, "Invalid or reserved capability: " + entry);
            String name = entry.getKey().equals("CapGlassLighting") ? "CAP_STAINED_GLASS" : javaName(entry.getKey());
            putUnique(cpp, name, 1L << bit);
        }
        Map<String, Long> java = new LinkedHashMap<>();
        for (Field field : ControlSharedMemory.class.getDeclaredFields()) {
            if (field.getName().startsWith("CAP_")) {
                putUnique(java, field.getName(), field.getLong(null));
            }
        }
        checkInventory("capabilities", cpp, java,
                IntStream.rangeClosed(0, 46).filter(bit -> bit != 37 && bit != 42).mapToLong(bit -> 1L << bit).boxed().collect(Collectors.toSet()));
        // A coordinated renumbering would still pass Java/C++ parity, but break mixed releases.
        require(ControlSharedMemory.CAP_WATER_BODIES == (1L << 32)
                        && ControlSharedMemory.CAP_ATLAS_SPRITE_BOUNDS == (1L << 33)
                        && ControlSharedMemory.CAP_VOXEL_LIGHTING == (1L << 34)
                        && ControlSharedMemory.CAP_LAVA == (1L << 35)
                        && ControlSharedMemory.CAP_LAVA_FLOW == (1L << 36)
                        && ControlSharedMemory.CAP_FLUID_PROFILES == (1L << 38)
                        && ControlSharedMemory.CAP_FLUID_APPEARANCE == (1L << 39)
                        && ControlSharedMemory.CAP_FLUID_TOPOLOGY == (1L << 40)
                        && ControlSharedMemory.CAP_FLUID_REVISIONS == (1L << 41)
                        && ControlSharedMemory.CAP_FLUID_HABITAT == (1L << 44)
                        && ControlSharedMemory.CAP_GLASS_FACES == (1L << 43)
                        && ControlSharedMemory.CAP_ANIMATED_PBR == (1L << 45)
                        && ControlSharedMemory.CAP_WATER_PARTICLE_KINDS == (1L << 46)
                        && DynamicGeometry.PARTICLE_KIND_QUADS == 0x84
                        && ParticleLighting.SPLASH == 0xb1 && ParticleLighting.BUBBLE == 0xb2
                        && HeightWire.BEGIN == 59 && HeightWire.ROWS == 60
                        && HeightWire.COMMIT == 61 && HeightWire.ABORT == 62
                        && BridgeWire.CHUNK_WATER_HABITAT == 63,
                "Incompatible high capability bits");
        require(Integer.decode(shm.get("SplashParticle")) == ParticleLighting.SPLASH
                        && Integer.decode(shm.get("BubbleParticle")) == ParticleLighting.BUBBLE,
                "Particle type markers must match the renderer");
        return cpp.size();
    }

    private static void putUnique(Map<String, Long> values, String name, long value) {
        require(!values.containsKey(name), "Duplicate name: " + name);
        require(!values.containsValue(value), "Duplicate ID or bit: " + name + " = " + value);
        values.put(name, value);
    }

    private static void checkInventory(String description, Map<String, Long> cpp, Map<String, Long> java,
                                       Set<Long> expectedValues) {
        require(new HashSet<>(cpp.values()).equals(expectedValues), description + " assigned values changed: " + cpp);
        var missing = new HashSet<>(cpp.keySet());
        missing.removeAll(java.keySet());
        var extra = new HashSet<>(java.keySet());
        extra.removeAll(cpp.keySet());
        require(missing.isEmpty() && extra.isEmpty(), description + " missing on Java: " + missing + ", Java only: " + extra);
        cpp.forEach((name, value) -> require(value.equals(java.get(name)),
                description + " " + name + ": Unreal=" + value + ", Java=" + java.get(name)));
    }

    private static Map<String, String> constants(String header) {
        Map<String, String> result = new LinkedHashMap<>();
        Matcher matcher = CONSTANT.matcher(header);
        while (matcher.find()) {
            require(result.putIfAbsent(matcher.group(1), matcher.group(2)) == null,
                    "Duplicate native constant " + matcher.group(1));
        }
        return result;
    }

    private static int checkWireConstants(Map<String, String> wire) throws Exception {
        Map<String, String> aliases = Map.ofEntries(
                Map.entry("TerrainLayers", "TERRAIN_BUCKETS"), Map.entry("AtlasRowsHeaderBytes", "ATLAS_HEADER_BYTES"),
                Map.entry("MaxSectionFrame", "MAX_SECTION_FRAME_BYTES"), Map.entry("FaceVegetationFlag", "FACE_VEGETATION"),
                Map.entry("EnvironmentStateExtendedBytes", "ENVIRONMENT_STATE_NETHER_BYTES"),
                Map.entry("GlassMaterialBytes", "SECTION_GLASS_MATERIAL_BYTES"), Map.entry("GlassBoxBytes", "SECTION_GLASS_BOX_BYTES"),
                Map.entry("MaxGlassParts", "MAX_SECTION_GLASS_PARTS"), Map.entry("MaxGlassPartEntries", "MAX_SECTION_GLASS_BOXES_PER_PART"),
                Map.entry("MaxMaterialLightBytes", "MAX_MATERIAL_LIGHTS_BYTES"), Map.entry("ClearCrackStage", "CLEAR_CRACK"),
                Map.entry("CrackTextureEdge", "CRACK_TILE_EDGE"), Map.entry("MaxChunkCoordinate", "MAX_DIRTY_CHUNK_COORD"),
                Map.entry("MaxDirtyDimensionBytes", "MAX_WORLD_DIMENSION_BYTES"),
                Map.entry("MaxInputEventsPerFrame", "MAX_INPUT_EVENTS"), Map.entry("MaxFileDropBytes", "MAX_FILE_DROP_SIZE"),
                Map.entry("ScrollHorizontal", "SCROLL_HORIZONTAL"), Map.entry("ScrollScreen", "SCROLL_SCREEN"));
        Set<String> javaFields = Arrays.stream(BridgeWire.class.getDeclaredFields()).map(Field::getName).collect(Collectors.toSet());
        Set<String> checked = new HashSet<>();
        for (String cppName : wire.keySet()) {
            String name = aliases.getOrDefault(cppName, javaName(cppName));
            if (javaFields.contains(name)) {
                compare(BridgeWire.class, name, evaluate(wire, cppName));
                checked.add(name);
            }
        }
        for (String name : List.of("MAGIC", "VERSION", "PORT", "SECTION_HEADER_BYTES", "SECTION_VERTEX_BYTES",
                "SECTION_QUAD_BYTES", "DYNAMIC_VERTEX_BYTES", "DYNAMIC_INSTANCE_BYTES", "ENVIRONMENT_STATE_BYTES",
                "ENVIRONMENT_STATE_NETHER_BYTES", "CLIPMAP_SETTINGS_BYTES", "LOD_CONTRACT_REQUEST_BYTES",
                "LOD_CLIENT_NEAR_STATE_BYTES", "DIRTY_CHUNK_HEADER_BYTES", "RUNTIME_PRESENTATION_BYTES",
                "MAX_CLIPMAP_MATERIAL_QUERY_BYTES", "CLIPMAP_MATERIAL_QUERY_HEADER_BYTES", "MAX_CLIPMAP_QUERY_BLOCKS",
                "MAX_CLIPMAP_QUERY_BIOMES", "MAX_CLIPMAP_KEY_BYTES", "MAX_CLIPMAP_MATERIAL_REPLY_BYTES",
                "CLIPMAP_MATERIAL_REPLY_HEADER_BYTES", "CLIPMAP_BLOCK_REPLY_FIXED_BYTES", "CLIPMAP_BIOME_REPLY_FIXED_BYTES",
                "MAX_CLIPMAP_REPLY_BLOCKS", "MAX_CLIPMAP_REPLY_BIOMES", "API_LIGHTS_HEADER_BYTES", "API_LIGHT_RECORD_BYTES",
                "MAX_API_LIGHTS", "PERF_CAPTURE_CONTROL_BYTES", "PERF_CAPTURE_RESULT_HEADER_BYTES",
                "MAX_PERF_CAPTURE_RESULT_BYTES", "EXTENDED_MAX_DYNAMIC_WORLD_VERTICES", "EXTENDED_MAX_DYNAMIC_INSTANCES",
                "EXTENDED_MAX_DYNAMIC_SCALE", "MAX_ATLAS_SPRITES", "ATLAS_SPRITE_BOUNDS_HEADER_BYTES",
                "ATLAS_SPRITE_BOUNDS_ENTRY_BYTES")) {
            require(checked.contains(name), "Missing required wire constant: " + name);
        }
        compare(BridgeWire.class, "MAX_INPUT_SIZE", evaluate(wire, "MaxInputFrameBytes") - Integer.BYTES);
        return checked.size() + 1;
    }

    private static void checkSharedMemory(String header) throws Exception {
        var shm = constants(header);
        compare(ControlSharedMemory.class, "UE_AUTOMATIC_LIGHTS", layout(header, "FShmHeader", "UeAutomaticLights"));
        checkAutomaticLights();
        for (String name : List.of("CameraSampleBytes", "CameraViewportGenerationOffset", "CameraMovementKnown",
                "CameraGroundedOnFoot")) {
            compare(ControlSharedMemory.class, javaName(name), evaluate(shm, name));
        }
        for (var alias : Map.of("VisualEffectsStructVersion", "STRUCT_VERSION", "VisualEffectsPayloadBytes", "PAYLOAD_BYTES",
                "VisualEffectsMinMappingBytes", "TOTAL_BYTES").entrySet()) {
            compare(VisualEffectsSharedMemory.class, alias.getValue(), evaluate(shm, alias.getKey()));
        }
        compare(VisualEffectsSharedMemory.class, "MAGIC", BridgeWire.MAGIC);
        compare(VisualEffectsSharedMemory.class, "VERSION", BridgeWire.VERSION);
        var vfxFlags = new HashSet<String>();
        for (String name : shm.keySet()) {
            if (!name.startsWith("VfxFlag") && !name.startsWith("PostFilter")) continue;
            String java = javaName(name.replaceFirst("^Vfx", ""));
            if (name.equals("VfxFlagRender3dCrosshair")) java = "FLAG_RENDER_3D_CROSSHAIR";
            compare(VisualEffectsSharedMemory.class, java, evaluate(shm, name));
            vfxFlags.add(java);
        }
        for (Field field : VisualEffectsSharedMemory.class.getDeclaredFields()) {
            if (field.getName().startsWith("FLAG_") || field.getName().startsWith("POST_FILTER_")) {
                require(vfxFlags.contains(field.getName()), "Missing native VFX flag: " + field.getName());
            }
        }
        compare(VisualEffectsSharedMemory.class, "MAPPING_SIZE_OFFSET", layout(header, "FVisualEffectsHeader", "MappingBytes"));
        compare(VisualEffectsSharedMemory.class, "STRUCT_VERSION_OFFSET", layout(header, "FVisualEffectsHeader", "StructVersion"));
        compare(VisualEffectsSharedMemory.class, "PAYLOAD_BYTES_OFFSET", layout(header, "FVisualEffectsHeader", "PayloadBytes"));
        long sequenceOffset = layout(header, "FVisualEffectsSharedMemory", "State");
        compare(VisualEffectsSharedMemory.class, "SEQ_OFFSET", sequenceOffset);
        compare(VisualEffectsSharedMemory.class, "DATA_OFFSET",
                sequenceOffset + layout(header, "FSequenceBlock<sizeof(FVisualEffectsState)>", "Words"));
    }

    private static void checkAutomaticLights() {
        var header = ByteBuffer.allocateDirect(64);
        int scene = 0x80000001;
        long tag = (long) scene << 32;
        require(!ControlSharedMemory.automaticLights(header, scene), "Older viewer must not enable automatic lights");
        SharedWords.LONG.setRelease(header, 40, 1L);
        require(!ControlSharedMemory.automaticLights(header, 0), "Uninitialized scene accepted automatic lights");
        SharedWords.LONG.setRelease(header, 40, tag | 1L);
        require(ControlSharedMemory.automaticLights(header, scene), "Active viewer policy was ignored");
        require(!ControlSharedMemory.automaticLights(header, scene + 1), "Automatic lights leaked across scenes");
        SharedWords.LONG.setRelease(header, 40, tag | 2L);
        require(!ControlSharedMemory.automaticLights(header, scene), "Only bit zero enables automatic lights");
    }

    private static long layout(String header, String struct, String field) {
        Matcher matcher = Pattern.compile("static_assert\\(offsetof\\(\\s*" + Pattern.quote(struct)
                + "\\s*,\\s*" + field + "\\s*\\)\\s*==\\s*(\\d+)\\s*\\)").matcher(header);
        require(matcher.find(), "Missing offsetof assertion for " + struct + "." + field);
        return Long.parseLong(matcher.group(1));
    }

    private static String javaName(String cpp) {
        return cpp.replaceAll("([a-z0-9])([A-Z])", "$1_$2").toUpperCase(Locale.ROOT);
    }

    private static void compare(Class<?> type, String name, double expected) throws Exception {
        Field field = type.getDeclaredField(name);
        require(Modifier.isStatic(field.getModifiers()) && Modifier.isFinal(field.getModifiers()), "Not a constant: " + name);
        field.setAccessible(true);
        double actual = ((Number) field.get(null)).doubleValue();
        require(Double.compare(actual, expected) == 0, name + ": Unreal=" + expected + ", Java=" + actual);
    }

    private static double evaluate(Map<String, String> values, String name) {
        String definition = values.get(name);
        require(definition != null, "Missing native constant " + name);
        var parser = new Expression(values, definition.replaceAll("\\s+", ""));
        double result = parser.shift();
        require(parser.cursor == parser.source.length(), "Unparsed native constant: " + name + " = " + definition);
        return result;
    }

    private static final class Expression {
        private static final Pattern OPERAND = Pattern.compile("0[xX][0-9a-fA-F]+[uUlL]*|\\d+\\.\\d+[fF]?|\\d+[uUlL]*|\\w+");
        final Map<String, String> values;
        final String source;
        int cursor;

        Expression(Map<String, String> values, String source) {
            this.values = values;
            this.source = source;
        }

        boolean take(String token) {
            if (!source.startsWith(token, cursor)) return false;
            cursor += token.length();
            return true;
        }

        double shift() {
            double result = sum();
            while (take("<<")) result = (long) result << (int) sum();
            return result;
        }

        double sum() {
            double result = product();
            while (true) {
                if (take("+")) result += product();
                else if (take("-")) result -= product();
                else return result;
            }
        }

        double product() {
            double result = atom();
            while (true) {
                if (take("*")) result *= atom();
                else if (take("/")) result = (long) result / (long) atom();
                else return result;
            }
        }

        double atom() {
            if (take("(")) {
                double result = shift();
                require(take(")"), "Missing ')' in " + source);
                return result;
            }
            Matcher matcher = OPERAND.matcher(source).region(cursor, source.length());
            require(matcher.lookingAt(), "Invalid native constant: " + source);
            String token = matcher.group();
            cursor = matcher.end();
            if (!Character.isDigit(token.charAt(0))) return evaluate(values, token);
            if (token.contains(".")) {
                return token.endsWith("f") || token.endsWith("F") ? Float.parseFloat(token) : Double.parseDouble(token);
            }
            return Long.decode(token.replaceFirst("[uUlL]+$", ""));
        }
    }

    private static void checkWave1Fixtures() throws IOException {
        var query = BridgeWire.decodeClipmapMaterialQuery(payload(
                "0000002e3381234567fedcba980101000f6d696e6563726166743a73746f6e6500106d696e6563726166743a706c61696e73", 51));
        require(query.equals(new BridgeWire.ClipmapMaterialQuery(0x81234567, 0xfedcba98,
                List.of("minecraft:stone"), List.of("minecraft:plains"))), "Material query fixture");
        byte[] reply = HexFormat.of().parseHex(
                "000000443481234567fedcba9800010001000f6d696e6563726166743a73746f6e650111223344556607080000106d696e6563726166743a706c61696e7302102030405060708090");
        require(ByteBuffer.wrap(reply).equals(BridgeWire.clipmapMaterialReply(0x81234567, 0xfedcba98,
                List.of(new BridgeWire.ClipmapBlockReply("minecraft:stone", 1, 0x11223344, 0x55, 0x66, 7, 8)),
                List.of(new BridgeWire.ClipmapBiomeReply("minecraft:plains", 2, 0x102030, 0x405060, 0x708090)))),
                "Material reply fixture");
        var light = new BridgeWire.ApiLight(0xdeadbeef, 2, 0x81, 0x123456, 14, 1.5, -2.25, 3.125,
                32.5f, 4.25f, 0.75f, (byte) -127, (byte) 0, (byte) 127, 45, 0xabcd);
        require(ByteBuffer.wrap(HexFormat.of().parseHex(
                "0000003b35812345670001deadbeef02811234560e3ff8000000000000c002000000000000400900000000000042020000408800003f40000081007f2dabcd"))
                .equals(BridgeWire.apiLights(0x81234567, List.of(light))), "API lights fixture");
        require(ByteBuffer.wrap(HexFormat.of().parseHex("0000000936fedcba9802801234"))
                .equals(BridgeWire.perfCaptureControl(0xfedcba98, 2, 0x80, 0x1234)), "Capture control fixture");
        var result = BridgeWire.decodePerfCaptureResult(payload(
                "0000002737fedcba98020312343fc00000401000003f400000001063617074757265732fe5b8a72e637376", 55));
        require(result.equals(new BridgeWire.PerfCaptureResult(0xfedcba98, 2, 3, 0x1234, 1.5f, 2.25f, 0.75f,
                "captures/\u5e27.csv")), "Capture result fixture");
    }

    private static ByteBuffer payload(String hex, int type) {
        var frame = ByteBuffer.wrap(HexFormat.of().parseHex(hex));
        require(frame.getInt() == frame.remaining() && Byte.toUnsignedInt(frame.get()) == type, "Fixture frame header");
        return frame.slice();
    }

    private static void checkWaterGrid() throws IOException {
        var columns = new WaterGridColumn[256];
        Arrays.fill(columns, WaterGridColumn.DRY);
        require(WaterGridColumn.WORLD_TOPOLOGY == 8, "World topology bit");
        var dry = WaterGridColumn.frame(7, -2, 3, columns, true);
        require(dry.remaining() == 1041 && dry.equals(WaterGridColumn.frame(7, -2, 3, columns, false)), "Dry grid");
        int upper = 0x0c05c080, lower = 0x0c05c078;
        columns[0] = new WaterGridColumn(upper, 0, 0, 0, 0, 0, false);
        var legacy = WaterGridColumn.frame(7, -2, 3, columns, false);
        require(legacy.remaining() == 1041 && legacy.getInt(0) == 1037 && legacy.getInt(17) == upper, "Legacy grid");
        try {
            WaterGridColumn.frame(7, -2, 3, columns, true);
            throw new AssertionError("Missing group");
        } catch (IllegalArgumentException expected) {
            require(expected.getMessage().contains("schemas"), "Mixed grid");
        }
        columns[0] = new WaterGridColumn(upper, 1, 2, 0, 0, 0, false).withLower(lower, 1, 2);
        columns[1] = new WaterGridColumn(upper, 1, 1, 0, 0, 0, false).withLower(lower, 1, 1);
        columns[255] = new WaterGridColumn(upper, 2, 0, 0, 0, 0, false);
        var frame = WaterGridColumn.frame(7, -2, 3, columns, true);
        var expected = ByteBuffer.allocate(1073).putInt(1069).put((byte) 37).putInt(7).putInt(-2).putInt(3);
        for (int i = 0; i < 256; ++i) expected.putInt((i < 2 || i == 255) ? upper : 0x04000000);
        expected.put(HexFormat.of().parseHex("00010003001200010c05c07800010200011100010c05c07800010100ff000002"));
        require(frame.equals(expected.flip()), "Sparse two-layer grid");
        Files.write(Path.of("fabric-grid37.bin"), frame.array());
        var linked = WaterGridColumn.frame(7, -2, 3, columns, true, section -> 100L+section);
        require(linked.remaining()==1097 && linked.getShort(1041)==2 && linked.getLong(1073)==384
                && linked.getLong(1081)==107 && linked.getLong(1089)==108,"Section tokens");
        Files.write(Path.of("fabric-grid37-v2.bin"), linked.array());
        var ambiguous = columns[0].withLower(0x0c05c070, 2, 15);
        require(ambiguous.overflow() && ambiguous.open() == 0 && ambiguous.lowerOpen() == 0
                && ambiguous.lower() == lower, "Ambiguous column must close both layers");
        Arrays.fill(columns, ambiguous);
        var full = WaterGridColumn.frame(7, -2, 3, columns, true);
        require(full.remaining() == 4117 && full.getShort(1043) == 256 && full.get(1046) == 0x30, "Maximum grid");
        System.out.println("Water grid passed: legacy, dry, mixed-schema rejection, cross-language fixture, overflow and max size");
    }

    private static void require(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
