package dev.minecraftue.bridge;

import java.io.IOException;
import java.nio.ByteBuffer;

final class BridgeWire {
    static final int MAGIC = 0x4D435545;
    static final int VERSION = 30;
    static final int PORT = 39182;
    static final int MAX_HEIGHT = 1024;
    static final int MAX_VIEW_DISTANCE = 32;
    static final int UNLIMITED_FPS = 260;
    static final int MAX_ATLAS_EDGE = 8192;
    static final int MAX_ATLAS_MIPS = 14;
    static final int ATLAS_HEADER_BYTES = 12;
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

    static final int RESET = 1;
    static final int RESET_PAYLOAD_BYTES = 16;
    static final int SECTION_MESH = 2;
    static final int DROP_CHUNK = 3;
    static final int ATLAS_ROWS = 6;
    static final int INPUT = 8;
    static final int INPUT_AVAILABILITY = 9;
    static final int UI = 10;
    static final int WORLD = 11;
    static final int MAX_WORLD_SAVE_PATH_BYTES = 4096;
    static final int MAX_WORLD_DIMENSION_BYTES = 256;
    static final int WINDOW = 12;
    static final int CLOSE = 13;
    static final int WINDOW_MODE = 14;
    static final int SCENE_READY = 15;
    static final int VIDEO_SETTINGS = 16;
    static final int VIDEO_SETTINGS_BYTES = 6;
    static final int CRACK_ATLAS = 17;
    static final int CRACK_UPDATE = 18;
    static final int FILE_DROP = 20;
    static final int CONTROL_SHM = 21;
    static final int GPU_UI = 23;
    static final int ENVIRONMENT_STATE = 24;
    static final int SECTION_LIGHTS = 25;
    static final int NORMAL_ATLAS_ROWS = 27;
    static final int PBR_ATLAS_ROWS = 28;
    static final int DYNAMIC_TEXTURE_ROWS = 29;
    static final int DYNAMIC_MESH = 30;
    static final int INSTANCE_BATCH = 31;
    static final int ATLAS_PATCH = 32;
    static final int ATLAS_REFERENCE = 33;
    static final int ATLAS_USE = 34;
    static final int CHUNK_PRECIPITATION = 35;
    static final int LIGHTNING_STRIKE = 36;
    static final int CHUNK_WATER_GRID = 37;
    static final int TERRAIN_SHM = 38;
    static final int CHUNK_WATER_BUBBLES = 39;
    static final int SECTION_GLASS = 40;
    static final int DYNAMIC_TEXTURE_EVICT = 41;
    static final int BEACON_BEAM = 42;
    static final int TERRAIN_EDIT_BATCH = 43;
    static final int CLIPMAP_SETTINGS = 44;
    static final int CLIPMAP_SETTINGS_BYTES = 8;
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
    static final int MAX_DYNAMIC_TEXTURES = 512;
    static final int MAX_DYNAMIC_TEXTURE_PIXELS = 4096 * 1024;
    static final int MAX_DYNAMIC_SCENE_PIXELS = 16 * 1024 * 1024;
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
    static final int MAX_MATERIAL_LIGHTS_BYTES = MAX_SECTION_LIGHTS_BYTES +
            MAX_SECTION_LIGHTS * (5 + SurfaceEmission.MAX_PATCHES * (SurfaceEmission.PATCH_BYTES + SurfaceEmission.SAMPLE_BYTES));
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
