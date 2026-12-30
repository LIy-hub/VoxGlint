package dev.minecraftue.bridge;

import java.io.IOException;
import java.lang.annotation.ElementType;
import java.lang.annotation.Retention;
import java.lang.annotation.RetentionPolicy;
import java.lang.annotation.Target;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.CharBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

final class BridgeWire {
    @Retention(RetentionPolicy.RUNTIME)
    @Target(ElementType.FIELD)
    @interface MessageId {}

    static final int MAGIC = 0x4D435545;
    static final int VERSION = 30;
    static final int PORT = 39182;
    static final int MAX_HEIGHT = 1024;
    static final int MAX_VIEW_DISTANCE = 32;
    static final int UNLIMITED_FPS = 260;
    static final int LEGACY_MAX_ATLAS_EDGE = 8192;
    static final int LEGACY_MAX_ATLAS_MIPS = 14;
    static final int MAX_ATLAS_EDGE = 16384;
    static final int MAX_ATLAS_MIPS = 15;
    static final int ATLAS_HEADER_BYTES = 12;
    static final int ATLAS_SPRITE_BOUNDS_HEADER_BYTES = 16;
    static final int ATLAS_SPRITE_BOUNDS_ENTRY_BYTES = 8;
    static final int MAX_ATLAS_SPRITES = 131069;
    static final int ATLAS_PACKET_BYTES = 256 * 1024;
    static final int ATLAS_PATCH_HEADER_BYTES = 10;
    static final int ATLAS_PATCH_REGION_BYTES = 10;
    static final int MAX_ATLAS_PATCH_REGIONS = 256;
    static final int MAX_SECTION_VERTICES = 1024 * 1024;
    static final int TERRAIN_BUCKETS = 6;
    static final int SOLID = 0;
    static final int CUTOUT = 1;
    static final int CUTOUT_NO_SHADOW = 2;
    static final int FOLIAGE = 3;
    static final int WATER = 4;
    static final int TRANSLUCENT = 5;
    static final int SECTION_HEADER_BYTES = 12 + TERRAIN_BUCKETS * Integer.BYTES;
    static final int SECTION_VERTEX_BYTES = 25;
    static final int SECTION_QUAD_BYTES = 1 + 4 * SECTION_VERTEX_BYTES;
    static final int SECTION_WATER_HEADER_BYTES = 8;
    static final int WATER_FACE_BYTES = 16;
    static final int SHORE_SEGMENT_BYTES = 17;
    static final int MAX_SHORE_SEGMENTS_PER_QUAD = 2;
    static final int MAX_SECTION_FRAME_BYTES = 1 + SECTION_HEADER_BYTES + SECTION_WATER_HEADER_BYTES
            + MAX_SECTION_VERTICES / 4 * (SECTION_QUAD_BYTES + MAX_SHORE_SEGMENTS_PER_QUAD * SHORE_SEGMENT_BYTES);
    static final int CHUNK_WATER_GRID_BYTES = 12 + 256 * Integer.BYTES;
    static final int GEOMETRIC_NORMAL = 6;
    static final int FACE_INDEX_MASK = 0x07;
    static final int FACE_EMISSION_MASK = 0x38;
    static final int FACE_VEGETATION = 0x80;
    static final int ENVIRONMENT_STATE_BYTES = 72;
    static final int ENVIRONMENT_STATE_NETHER_BYTES = 80;
    static final int CHUNK_PRECIPITATION_BYTES = 12 + 256 * Short.BYTES;
    static final int LIGHTNING_STRIKE_BYTES = 40;
    static final int SECTION_LIGHTS_HEADER_BYTES = 18;
    static final int SECTION_LIGHT_BYTES = 7;
    static final int SECTION_GLASS_HEADER_BYTES = 24;
    static final int SECTION_GLASS_MATERIAL_BYTES = 16;
    static final int SECTION_GLASS_BOX_BYTES = 28;
    static final int MAX_SECTION_GLASS_PARTS = 256;
    static final int MAX_SECTION_GLASS_BOXES_PER_PART = 4096;
    static final int MAX_UI_EDGE = 8192;
    static final int MAX_UI_PIXELS = 4096 * 4096;
    static final int CRACK_STAGES = 10;
    static final int CRACK_TILE_EDGE = 16;
    static final int CRACK_HEADER_BYTES = 21;
    static final int CRACK_VERTEX_BYTES = 20;
    static final int MAX_CRACK_VERTICES = 8192;
    static final int CLEAR_CRACK = 255;

    @MessageId
    static final int RESET = 1;
    static final int RESET_PAYLOAD_BYTES = 16;
    @MessageId
    static final int SECTION_MESH = 2;
    @MessageId
    static final int DROP_CHUNK = 3;
    @MessageId
    static final int ATLAS_ROWS = 6;
    @MessageId
    static final int INPUT = 8;
    @MessageId
    static final int INPUT_AVAILABILITY = 9;
    @MessageId
    static final int UI = 10;
    @MessageId
    static final int WORLD = 11;
    static final int MAX_WORLD_SAVE_PATH_BYTES = 4096;
    static final int MAX_WORLD_DIMENSION_BYTES = 256;
    @MessageId
    static final int WINDOW = 12;
    @MessageId
    static final int CLOSE = 13;
    @MessageId
    static final int WINDOW_MODE = 14;
    @MessageId
    static final int SCENE_READY = 15;
    @MessageId
    static final int VIDEO_SETTINGS = 16;
    static final int VIDEO_SETTINGS_BYTES = 6;
    @MessageId
    static final int CRACK_ATLAS = 17;
    @MessageId
    static final int CRACK_UPDATE = 18;
    @MessageId
    static final int FILE_DROP = 20;
    @MessageId
    static final int CONTROL_SHM = 21;
    @MessageId
    static final int GPU_UI = 23;
    @MessageId
    static final int ENVIRONMENT_STATE = 24;
    @MessageId
    static final int SECTION_LIGHTS = 25;
    @MessageId
    static final int NORMAL_ATLAS_ROWS = 27;
    @MessageId
    static final int PBR_ATLAS_ROWS = 28;
    @MessageId
    static final int DYNAMIC_TEXTURE_ROWS = 29;
    @MessageId
    static final int DYNAMIC_MESH = 30;
    @MessageId
    static final int INSTANCE_BATCH = 31;
    @MessageId
    static final int ATLAS_PATCH = 32;
    @MessageId
    static final int ATLAS_REFERENCE = 33;
    @MessageId
    static final int ATLAS_USE = 34;
    @MessageId
    static final int CHUNK_PRECIPITATION = 35;
    @MessageId
    static final int LIGHTNING_STRIKE = 36;
    @MessageId
    static final int CHUNK_WATER_GRID = 37;
    @MessageId
    static final int TERRAIN_SHM = 38;
    @MessageId
    static final int CHUNK_WATER_BUBBLES = 39;
    @MessageId
    static final int SECTION_GLASS = 40;
    @MessageId
    static final int DYNAMIC_TEXTURE_EVICT = 41;
    @MessageId
    static final int BEACON_BEAM = 42;
    @MessageId
    static final int TERRAIN_EDIT_BATCH = 43;
    @MessageId
    static final int CLIPMAP_SETTINGS = 44;
    static final int CLIPMAP_SETTINGS_BYTES = 8;
    @MessageId
    static final int VISUAL_EFFECTS_SHM = 45;
    static final int VISUAL_EFFECTS_SHM_BYTES = 24;
    @MessageId
    static final int LOD_CONTRACT_REQUEST = 46;
    static final int LOD_CONTRACT_REQUEST_BYTES = 12;
    @MessageId
    static final int LOD_CLIENT_NEAR_STATE = 47;
    static final int LOD_CLIENT_NEAR_STATE_BYTES = 18;
    @MessageId
    static final int DIRTY_CHUNK_BATCH = 48;
    static final int DIRTY_CHUNK_HEADER_BYTES = 9;
    static final int MAX_DIRTY_CHUNK_BATCH = 256;
    static final int MAX_DIRTY_CHUNK_COORD = 2_000_000;
    @MessageId
    static final int CLIPMAP_BLOCK_TEXTURES = 49;
    @MessageId
    static final int RUNTIME_PRESENTATION = 50;
    static final int RUNTIME_PRESENTATION_BYTES = 5;
    @MessageId
    static final int CLIPMAP_MATERIAL_QUERY = 51;
    @MessageId
    static final int CLIPMAP_MATERIAL_REPLY = 52;
    @MessageId
    static final int API_LIGHTS = 53;
    @MessageId
    static final int PERF_CAPTURE_CONTROL = 54;
    @MessageId
    static final int PERF_CAPTURE_RESULT = 55;
    @MessageId
    static final int EXTERNAL_LOD_SHM = 56;
    @MessageId
    static final int WATER_BODIES = 57;
    @MessageId
    static final int ATLAS_SPRITE_BOUNDS = 58;
    @MessageId
    static final int TERRAIN_HEIGHT_BEGIN = 59;
    @MessageId
    static final int TERRAIN_HEIGHT_ROWS = 60;
    @MessageId
    static final int TERRAIN_HEIGHT_COMMIT = 61;
    @MessageId
    static final int TERRAIN_HEIGHT_ABORT = 62;
    @MessageId
    static final int CHUNK_WATER_HABITAT = 63;
    static final int MAX_CLIPMAP_MATERIAL_QUERY_BYTES = 16 * 1024;
    static final int CLIPMAP_MATERIAL_QUERY_HEADER_BYTES = 10;
    static final int MAX_CLIPMAP_QUERY_BLOCKS = 128;
    static final int MAX_CLIPMAP_QUERY_BIOMES = 128;
    static final int MAX_CLIPMAP_KEY_BYTES = 256;
    static final int MAX_CLIPMAP_MATERIAL_REPLY_BYTES = 256 * 1024;
    static final int CLIPMAP_MATERIAL_REPLY_HEADER_BYTES = 12;
    static final int CLIPMAP_BLOCK_REPLY_FIXED_BYTES = 10;
    static final int CLIPMAP_BIOME_REPLY_FIXED_BYTES = 10;
    static final int MAX_CLIPMAP_REPLY_BLOCKS = 512;
    static final int MAX_CLIPMAP_REPLY_BIOMES = 1024;
    static final int API_LIGHTS_HEADER_BYTES = 6;
    static final int API_LIGHT_RECORD_BYTES = 52;
    static final int MAX_API_LIGHTS = 256;
    static final int PERF_CAPTURE_CONTROL_BYTES = 8;
    static final int PERF_CAPTURE_RESULT_HEADER_BYTES = 22;
    static final int MAX_PERF_CAPTURE_RESULT_BYTES = 22 + 4096;
    static final int EXTERNAL_LOD_SHM_BYTES = 24;
    static final int EXTENDED_MAX_DYNAMIC_WORLD_VERTICES = 131072;
    static final int EXTENDED_MAX_DYNAMIC_INSTANCES = 2048;
    static final float EXTENDED_MAX_DYNAMIC_SCALE = 64.0f;
    static final int PRESENTATION_PREPARE = 1;
    static final int PRESENTATION_GRANT = 2;
    static final int PRESENTATION_DETACH = 3;
    static final int PRESENTATION_RELEASED = 4;
    static final int PRESENTATION_EXIT = 5;
    static final int MAX_CLIPMAP_BLOCK_TEXTURES_BYTES = 512 * 1024;
    static final int BEACON_BEAM_HEADER_BYTES = 18;
    static final int BEACON_SEGMENT_BYTES = 6;
    static final int ATLAS_CACHE_REJECTED = 1;
    static final int ATLAS_CACHE_READY = 2;
    static final int ATLAS_CACHE_PREPARING = 3;
    static final int DYNAMIC_WORLD = 0;
    static final int DYNAMIC_HAND = 1;
    static final int DYNAMIC_LOCAL_PLAYER = 2;
    static final int DYNAMIC_PARTICLES = 3;
    static final int DYNAMIC_TEXTURE_TRANSFER = 4;
    static final int BEACON_TRANSFER = 5;
    static final int DYNAMIC_TRANSFER_COUNT = 6;
    static final int DYNAMIC_TEXTURE_HEADER_BYTES = 16;
    static final int DYNAMIC_MESH_HEADER_BYTES = 19;
    static final int DYNAMIC_MESH_SPECIAL_EXT_BYTES = 5;
    static final int DYNAMIC_BATCH_HEADER_BYTES = 11;
    static final int DYNAMIC_INSTANCE_BYTES = 52;
    static final int DYNAMIC_VERTEX_BYTES = 30;
    static final int LEGACY_MAX_DYNAMIC_TEXTURES = 512;
    static final long LEGACY_MAX_DYNAMIC_TEXTURE_PIXELS = 4096L * 1024;
    static final long LEGACY_MAX_DYNAMIC_SCENE_PIXELS = 16L * 1024 * 1024;
    static final int MAX_DYNAMIC_TEXTURES = 2048;
    static final long MAX_DYNAMIC_TEXTURE_PIXELS = 64L * 1024 * 1024;
    static final long MAX_DYNAMIC_SCENE_PIXELS = 256L * 1024 * 1024;
    static final int MAX_DYNAMIC_PART_VERTICES = 8192;
    static final int MAX_DYNAMIC_WORLD_VERTICES = 32768;
    static final int MAX_DYNAMIC_HAND_VERTICES = 8192;
    static final int MAX_DYNAMIC_LOCAL_PLAYER_VERTICES = 8192;
    static final int MAX_PARTICLE_VERTICES = 65536;
    static final float MAX_PARTICLE_LOCAL_POSITION = 4096;
    static final int BLEND_MASKED = 0;
    static final int BLEND_ALPHA = 1;
    static final int BLEND_ADD_ALPHA = 2;
    static final int BLEND_PREMULTIPLIED = 3;
    static final int BLEND_ADD = 4;
    static final int PARTICLE_NO_DEPTH_TEST = 8;
    static final int DYNAMIC_EMISSION_SHIFT = 1;
    static final int DYNAMIC_EMISSION_FULLBRIGHT = 5;
    static final int DYNAMIC_EMISSION_LIGHT_MAX = 6;
    static final int DYNAMIC_NO_SHADOW = 1 << 4;
    static final int DYNAMIC_TEXT_SURFACE = 1 << 5;
    static final int DYNAMIC_SORT_LAYER_SHIFT = 6;
    static final int DYNAMIC_SHADER_STANDARD = 0;
    static final int DYNAMIC_SHADER_END_PORTAL = 1;
    static final int DYNAMIC_SHADER_END_GATEWAY = 2;
    static final int DYNAMIC_SHADER_ADDITIVE = 3;
    static final int DYNAMIC_SHADER_UNLIT = 4;
    static final int DYNAMIC_SHADER_SUBMERGED_ITEM = 5;
    static final int MAX_DYNAMIC_INSTANCES = 512;
    static final int DYNAMIC_WHITE = 0;
    static final int DYNAMIC_BLOCK_ATLAS = 1;
    static final int CONTROL_SHM_BYTES = 32;
    static final int TERRAIN_SHM_BYTES = 25;
    static final int TERRAIN_SHM_BATCHED_BYTES = TERRAIN_SHM_BYTES + Long.BYTES;
    static final int TERRAIN_EDIT_BATCH_HEADER_BYTES = Integer.BYTES + Long.BYTES + Short.BYTES;
    static final int TERRAIN_EDIT_COLUMN_BYTES = 2 * Integer.BYTES + Long.BYTES;
    static final int MAX_SECTION_LIGHTS = 16 * 16 * 16;
    static final int MAX_SECTION_LIGHTS_BYTES = SECTION_LIGHTS_HEADER_BYTES + MAX_SECTION_LIGHTS * SECTION_LIGHT_BYTES;
    static final int SURFACE_MAX_PATCHES = 32;
    static final int SURFACE_PATCH_BYTES = 23;
    static final int SURFACE_SAMPLE_BYTES = 24;
    static final int MAX_MATERIAL_LIGHTS_BYTES = MAX_SECTION_LIGHTS_BYTES +
            MAX_SECTION_LIGHTS * (5 + SURFACE_MAX_PATCHES * (SURFACE_PATCH_BYTES + SURFACE_SAMPLE_BYTES));
    static final int MAX_FILE_DROP_SIZE = 32 * 1024;
    static final int MAX_DROPPED_FILES = 32;
    static final int MAX_FILE_PATH_BYTES = 4096;
    static final int CAMERA_PAYLOAD_BYTES = 89;
    static final int PLAYER_VIEW_NONE = 0;
    static final int PLAYER_VIEW_FIRST_PERSON = 1;
    static final int PLAYER_VIEW_WORLD = 2;
    static final int INPUT_BASE_SIZE = 69;
    static final int MAX_TERRAIN_RELEASES = 32;
    static final int UI_NOTICE_BYTES = 30;
    static final int GPU_UI_OFFER_BYTES = 37;
    static final int UI_SLOTS = 3;
    static final int UI_SLOT_BYTES = MAX_UI_PIXELS * 4;
    static final int INPUT_EVENT_SIZE = 6;
    static final int MAX_INPUT_EVENTS = 64;
    static final int MAX_INPUT_SIZE = INPUT_BASE_SIZE + MAX_INPUT_EVENTS * INPUT_EVENT_SIZE + MAX_TERRAIN_RELEASES * Long.BYTES;
    static final int MOUSE_BUTTONS = 5;
    static final int SCAN_CODES = 512;
    static final int CHARACTER = 3;
    static final int POINTER_MOVE = 4;
    static final int POINTER_DOWN = 5;
    static final int POINTER_UP = 6;
    static final int GAMEPLAY_DOWN = 7;
    static final int GAMEPLAY_UP = 8;
    static final int SCROLL = 9;
    static final int SCROLL_HORIZONTAL = 1;
    static final int SCROLL_SCREEN = 2;
    static final int POINTER_SCALE = 8192;
    static final float MAX_WHEEL_DELTA = 512;
    static final float MAX_MOUSE_DELTA = 16384;

    private BridgeWire() {}

    static ByteBuffer frame(int type, int payloadSize) {
        return ByteBuffer.allocate(5 + payloadSize).putInt(1 + payloadSize).put((byte) type);
    }

    // Java int stores unsigned wire IDs by bit pattern. Channels and other narrow unsigned fields are int.
    record ClipmapMaterialQuery(int worldSerial, int requestId, List<String> blocks, List<String> biomes) {}
    record ClipmapBlockReply(String key, int status, int rgba, int roughness, int emissive, int tintKind, int flags) {}
    record ClipmapBiomeReply(String key, int status, int grassRgb, int foliageRgb, int waterRgb) {}
    record ApiLight(int lightId, int kind, int flags, int rgb, int innerConeHalfDeg,
                    double x, double y, double z, float intensityLumens, float radiusBlocks, float sourceRadiusCm,
                    byte dirX, byte dirY, byte dirZ, int outerConeHalfDeg, int volumetricScaleFixed) {}
    record PerfCaptureResult(int requestId, int status, int mode, int capturedFrames,
                             float avgFrameMs, float p95FrameMs, float avgGpuMs, String path) {}

    static ClipmapMaterialQuery decodeClipmapMaterialQuery(ByteBuffer payload) throws IOException {
        ByteBuffer input = payload.slice().order(ByteOrder.BIG_ENDIAN);
        if (input.remaining() < CLIPMAP_MATERIAL_QUERY_HEADER_BYTES
                || input.remaining() > MAX_CLIPMAP_MATERIAL_QUERY_BYTES) {
            throw new IOException("Invalid clipmap material query size");
        }
        int worldSerial = input.getInt(), requestId = input.getInt();
        int blocks = Byte.toUnsignedInt(input.get()), biomes = Byte.toUnsignedInt(input.get());
        if (blocks > MAX_CLIPMAP_QUERY_BLOCKS || biomes > MAX_CLIPMAP_QUERY_BIOMES) {
            throw new IOException("Invalid clipmap material query counts");
        }
        var blockKeys = new ArrayList<String>(blocks);
        var biomeKeys = new ArrayList<String>(biomes);
        for (int i = 0; i < blocks; i++) {
            blockKeys.add(readText(input, 1, MAX_CLIPMAP_KEY_BYTES));
        }
        for (int i = 0; i < biomes; i++) {
            biomeKeys.add(readText(input, 1, MAX_CLIPMAP_KEY_BYTES));
        }
        requireConsumed(input);
        return new ClipmapMaterialQuery(worldSerial, requestId, List.copyOf(blockKeys), List.copyOf(biomeKeys));
    }

    static ByteBuffer clipmapMaterialReply(int worldSerial, int requestId,
                                          List<ClipmapBlockReply> blocks, List<ClipmapBiomeReply> biomes) {
        if (blocks.size() > MAX_CLIPMAP_REPLY_BLOCKS || biomes.size() > MAX_CLIPMAP_REPLY_BIOMES) {
            throw new IllegalArgumentException("Clipmap material reply counts exceed wire limits");
        }
        var keys = new ArrayList<ByteBuffer>(blocks.size() + biomes.size());
        int size = CLIPMAP_MATERIAL_REPLY_HEADER_BYTES
                + blocks.size() * (Short.BYTES + CLIPMAP_BLOCK_REPLY_FIXED_BYTES)
                + biomes.size() * (Short.BYTES + CLIPMAP_BIOME_REPLY_FIXED_BYTES);
        for (var block : blocks) {
            keys.add(encodeKey(block.key()));
        }
        for (var biome : biomes) {
            keys.add(encodeKey(biome.key()));
        }
        for (var key : keys) {
            size += key.remaining();
        }
        if (size > MAX_CLIPMAP_MATERIAL_REPLY_BYTES) {
            throw new IllegalArgumentException("Clipmap material reply exceeds wire size");
        }
        var output = frame(CLIPMAP_MATERIAL_REPLY, size).putInt(worldSerial).putInt(requestId)
                .putShort((short) blocks.size()).putShort((short) biomes.size());
        int index = 0;
        for (var block : blocks) {
            putText(output, keys.get(index++));
            output.put(u8(block.status())).putInt(block.rgba()).put(u8(block.roughness())).put(u8(block.emissive()))
                    .put(u8(block.tintKind())).put(u8(block.flags())).put((byte) 0);
        }
        for (var biome : biomes) {
            putText(output, keys.get(index++));
            output.put(u8(biome.status()));
            putRgb(output, biome.grassRgb());
            putRgb(output, biome.foliageRgb());
            putRgb(output, biome.waterRgb());
        }
        return output.flip();
    }

    static ByteBuffer apiLights(int worldSerial, List<ApiLight> lights) {
        if (lights.size() > MAX_API_LIGHTS) {
            throw new IllegalArgumentException("Too many API lights");
        }
        var output = frame(API_LIGHTS, API_LIGHTS_HEADER_BYTES + lights.size() * API_LIGHT_RECORD_BYTES)
                .putInt(worldSerial).putShort((short) lights.size());
        for (var light : lights) {
            if (!Double.isFinite(light.x()) || !Double.isFinite(light.y()) || !Double.isFinite(light.z())
                    || !Float.isFinite(light.intensityLumens()) || !Float.isFinite(light.radiusBlocks())
                    || !Float.isFinite(light.sourceRadiusCm())) {
                throw new IllegalArgumentException("API light values must be finite");
            }
            output.putInt(light.lightId()).put(u8(light.kind())).put(u8(light.flags()));
            putRgb(output, light.rgb());
            output.put(u8(light.innerConeHalfDeg())).putDouble(light.x()).putDouble(light.y()).putDouble(light.z())
                    .putFloat(light.intensityLumens()).putFloat(light.radiusBlocks()).putFloat(light.sourceRadiusCm())
                    .put(light.dirX()).put(light.dirY()).put(light.dirZ()).put(u8(light.outerConeHalfDeg()))
                    .putShort(u16(light.volumetricScaleFixed()));
        }
        return output.flip();
    }

    static ByteBuffer perfCaptureControl(int requestId, int command, int flags, int frameCount) {
        return frame(PERF_CAPTURE_CONTROL, PERF_CAPTURE_CONTROL_BYTES).putInt(requestId)
                .put(u8(command)).put(u8(flags)).putShort(u16(frameCount)).flip();
    }

    static PerfCaptureResult decodePerfCaptureResult(ByteBuffer payload) throws IOException {
        ByteBuffer input = payload.slice().order(ByteOrder.BIG_ENDIAN);
        if (input.remaining() < PERF_CAPTURE_RESULT_HEADER_BYTES || input.remaining() > MAX_PERF_CAPTURE_RESULT_BYTES) {
            throw new IOException("Invalid performance capture result size");
        }
        int requestId = input.getInt(), status = Byte.toUnsignedInt(input.get()), mode = Byte.toUnsignedInt(input.get());
        int capturedFrames = Short.toUnsignedInt(input.getShort());
        float avg = input.getFloat(), p95 = input.getFloat(), gpu = input.getFloat();
        if (!Float.isFinite(avg) || !Float.isFinite(p95) || !Float.isFinite(gpu)) {
            throw new IOException("Performance capture timings must be finite");
        }
        String path = readText(input, 0, MAX_PERF_CAPTURE_RESULT_BYTES - PERF_CAPTURE_RESULT_HEADER_BYTES);
        requireConsumed(input);
        return new PerfCaptureResult(requestId, status, mode, capturedFrames, avg, p95, gpu, path);
    }

    private static String readText(ByteBuffer input, int minBytes, int maxBytes) throws IOException {
        if (input.remaining() < Short.BYTES) {
            throw new IOException("Missing UTF-8 length");
        }
        int bytes = Short.toUnsignedInt(input.getShort());
        if (bytes < minBytes || bytes > maxBytes || bytes > input.remaining()) {
            throw new IOException("Invalid UTF-8 length");
        }
        String text = StandardCharsets.UTF_8.newDecoder().decode(input.slice(input.position(), bytes)).toString();
        if (text.indexOf(0) >= 0) {
            throw new IOException("NUL in wire text");
        }
        input.position(input.position() + bytes);
        return text;
    }

    private static ByteBuffer encodeKey(String key) {
        if (key.isEmpty() || key.length() > MAX_CLIPMAP_KEY_BYTES || key.indexOf(0) >= 0) {
            throw new IllegalArgumentException("Invalid clipmap material key");
        }
        try {
            ByteBuffer bytes = StandardCharsets.UTF_8.newEncoder().encode(CharBuffer.wrap(key));
            if (bytes.remaining() > MAX_CLIPMAP_KEY_BYTES) {
                throw new IllegalArgumentException("Clipmap material key exceeds wire size");
            }
            return bytes;
        } catch (CharacterCodingException e) {
            throw new IllegalArgumentException("Invalid clipmap material key", e);
        }
    }

    private static void putText(ByteBuffer output, ByteBuffer bytes) {
        output.putShort((short) bytes.remaining()).put(bytes);
    }

    private static void putRgb(ByteBuffer output, int rgb) {
        if ((rgb & 0xff00_0000) != 0) {
            throw new IllegalArgumentException("RGB must fit 24 bits");
        }
        output.put((byte) (rgb >>> 16)).put((byte) (rgb >>> 8)).put((byte) rgb);
    }

    private static byte u8(int value) {
        if ((value & ~0xff) != 0) throw new IllegalArgumentException("Value exceeds u8: " + value);
        return (byte) value;
    }

    private static short u16(int value) {
        if ((value & ~0xffff) != 0) throw new IllegalArgumentException("Value exceeds u16: " + value);
        return (short) value;
    }

    private static void requireConsumed(ByteBuffer input) throws IOException {
        if (input.hasRemaining()) throw new IOException("Trailing bytes in bridge payload");
    }

    static ByteBuffer reset(long nonce) {
        return frame(RESET, RESET_PAYLOAD_BYTES).putInt(MAGIC).putInt(VERSION).putLong(nonce).flip();
    }

    static boolean acceptsReset(ByteBuffer input, int size, long nonce) throws ProtocolMismatch {
        if (size != RESET_PAYLOAD_BYTES + 1 || input.getInt() != MAGIC) {
            return false;
        }
        int version = input.getInt();
        if (input.getLong() != nonce) {
            return false;
        }
        requireProtocol(version);
        return true;
    }

    static int readRendererPort(String status, long pid) throws IOException {
        String[] fields = status.strip().split("\\s+");
        try {
            if (fields.length < 2 || Long.parseLong(fields[0]) != pid) {
                throw new IOException("Renderer returned an invalid startup PID");
            }
            requireProtocol(Integer.parseUnsignedInt(fields[1]));
            if (fields.length != 3) {
                throw new IOException("Renderer returned an invalid startup response");
            }
            int port = Integer.parseInt(fields[2]);
            if (port < 1 || port > 65535) {
                throw new IOException("Renderer returned an invalid loopback port");
            }
            return port;
        } catch (NumberFormatException e) {
            throw new IOException("Renderer returned an invalid startup response", e);
        }
    }

    private static void requireProtocol(int rendererProtocol) throws ProtocolMismatch {
        if (rendererProtocol != VERSION) {
            throw new ProtocolMismatch(rendererProtocol);
        }
    }

    static final class ProtocolMismatch extends IOException {
        final String rendererProtocol;

        private ProtocolMismatch(int rendererProtocol) {
            super("Renderer protocol " + Integer.toUnsignedString(rendererProtocol)
                    + " differs from Mod protocol " + VERSION);
            this.rendererProtocol = Integer.toUnsignedString(rendererProtocol);
        }
    }
}
