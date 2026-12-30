package dev.minecraftue.bridge;

import net.minecraft.world.phys.shapes.Shapes;
import net.minecraft.world.phys.shapes.VoxelShape;

import java.lang.invoke.VarHandle;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.UUID;

/**
 * 64-byte cache-line aligned shared memory for ultra-low-latency camera,
 * look-epoch arbitration, block selection outline, and first-person hand state.
 * Layout matches ue-renderer/Source/MinecraftUEViewer/Private/BridgeShmProtocol.h byte-for-byte.
 */
final class ControlSharedMemory implements AutoCloseable {
    static final int MAGIC = BridgeWire.MAGIC;
    static final int VERSION = BridgeWire.VERSION;
    static final int CAMERA_VIEWPORT_GENERATION_OFFSET = 96;
    static final int CAMERA_SAMPLE_BYTES = 104;
    static final int CAMERA_MOVEMENT_KNOWN = 1 << 0;
    static final int CAMERA_GROUNDED_ON_FOOT = 1 << 1;

    // McToUeState.flags bits
    static final int FLAG_IN_WORLD = 1 << 0;
    static final int FLAG_GAMEPLAY_LOOK = 1 << 1;
    static final int FLAG_GUI_OPEN = 1 << 2;
    static final int FLAG_IS_PAUSED = 1 << 3;
    static final int FLAG_SNEAKING = 1 << 4;
    static final int FLAG_SPRINTING = 1 << 5;
    static final int FLAG_SWIMMING = 1 << 6;
    static final int FLAG_USING_ITEM = 1 << 7;
    static final int FLAG_HAS_BLOCK_HIT = 1 << 8;
    static final int FLAG_INVERT_X = 1 << 9;
    static final int FLAG_INVERT_Y = 1 << 10;
    static final int FLAG_HAS_EYE_POSE = 1 << 11;

    // UeToMcLook.flags bits
    static final int LOOK_FLAG_ACTIVE = 1 << 0;

    private static final int UE_CAPS = 16;
    private static final int MAPPING_SIZE = 24;
    private static final int UE_OUTPUT_FPS = 32;
    private static final int UE_AUTOMATIC_LIGHTS = 40;
    static final long CAP_WATER_BUBBLES = 1L << 0;
    static final long CAP_COVERED_FACE_LIGHTS = 1L << 1;
    static final long CAP_SELECTION_OUTLINE = 1L << 2;
    static final long CAP_VEGETATION_SHADING = 1L << 3;
    static final long CAP_MATERIAL_LIGHTS = 1L << 4;
    static final long CAP_TEXTURE_EMISSION = 1L << 5;
    static final long CAP_STAINED_GLASS = 1L << 6;
    static final long CAP_MINERAL_GLOW = 1L << 7;
    static final long CAP_BEACON_BEAMS = 1L << 8;
    static final long CAP_SMALL_EMITTER_FACES = 1L << 9;
    static final long CAP_INNER_FOLIAGE_FACES = 1L << 10;
    static final long CAP_DYNAMIC_RENDER_STATES = 1L << 11;
    static final long CAP_DYNAMIC_SPECIAL_MATERIALS = 1L << 12;
    static final long CAP_TERRAIN_EDIT_BATCH = 1L << 13;
    static final long CAP_WORLD_SAVE = 1L << 14;
    static final long CAP_CLIPMAP_SETTINGS = 1L << 15;
    static final long CAP_NETHER_ATMOSPHERE = 1L << 16;
    static final long CAP_VISUAL_EFFECTS_SHM = 1L << 17;
    static final long CAP_CAMERA_BOB_RIGID = 1L << 18;
    static final long CAP_SCREEN_EFFECTS_V1 = 1L << 19;
    static final long CAP_LOD_CONTRACT = 1L << 20;
    static final long CAP_DIRTY_CHUNKS = 1L << 21;
    static final long CAP_EXTENDED_ATLAS = 1L << 22;
    static final long CAP_RUNTIME_PRESENTATION = 1L << 23;
    static final long CAP_CLIPMAP_MATERIAL_LOOKUP = 1L << 24;
    static final long CAP_API_LIGHTS = 1L << 25;
    static final long CAP_PERF_CAPTURE_CONTROL = 1L << 26;
    static final long CAP_EXTENDED_DYNAMIC_LIMITS = 1L << 27;
    static final long CAP_EXTERNAL_LOD_SHM = 1L << 28;
    static final long CAP_EXTERNAL_LOD_FLUID_CORNERS = 1L << 29;
    static final long CAP_EXTERNAL_LOD_VOXY_MODELS = 1L << 30;
    static final long CAP_FRAME_TIMING = 1L << 31;
    static final long CAP_WATER_BODIES = 1L << 32;
    static final long CAP_ATLAS_SPRITE_BOUNDS = 1L << 33;
    static final long CAP_VOXEL_LIGHTING = 1L << 34;
    static final long CAP_LAVA = 1L << 35;
    static final long CAP_FLUID_PROFILES = 1L << 38;
    static final long CAP_FLUID_APPEARANCE = 1L << 39;
    static final long CAP_FLUID_TOPOLOGY = 1L << 40;
    static final long CAP_FLUID_REVISIONS = 1L << 41;
    // Bit 42 retired: the legacy packet overlapped the POM begin message.
    static final long CAP_FLUID_HABITAT = 1L << 44;
    static final long CAP_GLASS_FACES = 1L << 43;
    static final long CAP_ANIMATED_PBR = 1L << 45;
    static final long CAP_WATER_PARTICLE_KINDS = 1L << 46;
    static final long CAP_LAVA_FLOW = 1L << 36;
    private static final int MC_SEQ = 64;
    private static final int MC_DATA = 128;
    private static final int LOOK_SEQ = 320;
    private static final int LOOK_DATA = 384;
    private static final int CAMERA_SEQ = 448;
    private static final int CAMERA_DATA = 512;
    private static final int SELECTION_SEQ = 640;
    private static final int SELECTION_DATA = 704;
    private static final int MAX_SELECTION_EDGES = 256;
    private static final int SELECTION_HEADER_BYTES = 8;
    private static final int SELECTION_EDGE_BYTES = 6 * Float.BYTES;
    private static final long TOTAL_BYTES =
            (SELECTION_DATA + SELECTION_HEADER_BYTES + MAX_SELECTION_EDGES * SELECTION_EDGE_BYTES + 63L) & ~63L;

    private final UUID id = UUID.randomUUID();
    private final SharedMemory memory;
    private final ByteBuffer segment;
    private final ByteBuffer stateBytes = ByteBuffer.allocate(192).order(ByteOrder.LITTLE_ENDIAN);
    private final ByteBuffer lookBytes = ByteBuffer.allocate(40).order(ByteOrder.LITTLE_ENDIAN);
    private final ByteBuffer selectionBytes = ByteBuffer.allocate(
            SELECTION_HEADER_BYTES + (MAX_SELECTION_EDGES + 1) * SELECTION_EDGE_BYTES).order(ByteOrder.LITTLE_ENDIAN);
    private boolean closed;
    private long mcSeq;
    private long cameraSeq;
    private long selectionSeq;
    private int selectionRevision;
    private VoxelShape lastSelectionOutline;

    ControlSharedMemory(long nonce) {
        memory = SharedMemory.create(id, TOTAL_BYTES);
        segment = memory.buffer();
        SharedWords.INT.set(segment, 0, MAGIC);
        SharedWords.INT.set(segment, 4, VERSION);
        SharedWords.LONG.set(segment, 8, nonce);
        SharedWords.LONG.set(segment, MAPPING_SIZE, TOTAL_BYTES);
    }

    boolean supportsWaterBubbles() {
        return supports(CAP_WATER_BUBBLES);
    }

    boolean supports(long capability) {
        return (peerCapabilities() & capability) != 0;
    }

    synchronized long peerCapabilities() {
        return closed ? 0 : (long) SharedWords.LONG.getAcquire(segment, UE_CAPS);
    }

    synchronized boolean automaticLights(int scene) {
        return !closed && automaticLights(segment, scene);
    }

    static boolean automaticLights(ByteBuffer header, int scene) {
        // Only the viewer knows the active preset after Auto and command-line overrides.
        long policy = (long) SharedWords.LONG.getAcquire(header, UE_AUTOMATIC_LIGHTS);
        return scene != 0 && (int) (policy >>> 32) == scene && (policy & 1L) != 0;
    }

    synchronized float readOutputFps(int scene) {
        if (closed) {
            return -1;
        }
        long sample = (long) SharedWords.LONG.getAcquire(segment, UE_OUTPUT_FPS);
        if (sample == 0 || (int) (sample >>> 32) != scene) {
            return -1;
        }
        float fps = Float.intBitsToFloat((int) sample);
        return Float.isFinite(fps) && fps > 0 ? fps : 0;
    }

    UUID id() {
        return id;
    }

    synchronized void publishState(StateSnapshot s, VoxelShape outline) {
        if (closed) {
            return;
        }
        int revision = publishSelectionOutline(outline);
        stateBytes.clear();
        stateBytes.putInt(s.worldSerial).putInt(s.flags).putLong(s.tickId).putLong(s.tickTimeNs)
                .putLong(s.overrideEpoch).putInt(s.teleportEpoch).putInt(s.hitBlockX).putInt(s.hitBlockY).putInt(s.hitBlockZ)
                .putDouble(s.prevX).putDouble(s.prevY).putDouble(s.prevZ)
                .putDouble(s.currX).putDouble(s.currY).putDouble(s.currZ).putDouble(s.mouseFactor)
                .putFloat(s.prevEyeHeight).putFloat(s.currEyeHeight).putFloat(s.forcedYaw).putFloat(s.forcedPitch)
                .putFloat(s.verticalFov).putFloat(s.aspectRatio).putFloat(s.mainHandSwing).putFloat(s.mainHandEquip)
                .putFloat(s.offHandSwing).putFloat(s.offHandEquip).putFloat(s.useProgress)
                .put(s.hitFace).put(s.useAction).putShort((short) revision)
                .putLong(s.mainHandModelHash).putLong(s.offHandModelHash).putDouble(s.eyeX).putDouble(s.eyeY).putDouble(s.eyeZ);
        mcSeq = SharedWords.publish(segment, MC_SEQ, MC_DATA, mcSeq, stateBytes, stateBytes.capacity());
    }

    private int publishSelectionOutline(VoxelShape outline) {
        if (outline == null) {
            return 0;
        }
        if (outline != lastSelectionOutline) {
            int edgeCount = writeSelectionEdges(outline);
            if (edgeCount > MAX_SELECTION_EDGES) {
                edgeCount = writeSelectionEdges(Shapes.create(outline.bounds()));
            }
            selectionRevision = selectionRevision % 0xffff + 1;
            selectionBytes.putShort(0, (short) selectionRevision).putShort(2, (short) edgeCount).putInt(4, 0);
            selectionSeq = SharedWords.publish(segment, SELECTION_SEQ, SELECTION_DATA, selectionSeq,
                    selectionBytes, SELECTION_HEADER_BYTES + edgeCount * SELECTION_EDGE_BYTES);
            lastSelectionOutline = outline;
        }
        return selectionRevision;
    }

    private int writeSelectionEdges(VoxelShape outline) {
        selectionBytes.clear().position(SELECTION_HEADER_BYTES);
        outline.forAllEdges((ax, ay, az, bx, by, bz) -> {
            if (selectionBytes.remaining() >= SELECTION_EDGE_BYTES) {
                selectionBytes.putFloat((float) ax).putFloat((float) ay).putFloat((float) az)
                        .putFloat((float) bx).putFloat((float) by).putFloat((float) bz);
            }
        });
        return (selectionBytes.position() - SELECTION_HEADER_BYTES) / SELECTION_EDGE_BYTES;
    }

    synchronized void publishCamera(ByteBuffer pose) {
        if (!closed) {
            cameraSeq = SharedWords.publish(segment, CAMERA_SEQ, CAMERA_DATA, cameraSeq, pose, pose.capacity());
            SessionPerf.counter("camera", cameraSeq, pose.capacity(), 0);
        }
    }

    synchronized boolean readUeLook(LookSample out) {
        if (closed) {
            return false;
        }
        for (int retry = 0; retry < 4; retry++) {
            long before = (long) SharedWords.LONG.getAcquire(segment, LOOK_SEQ);
            if (before == 0L || (before & 1L) != 0L) {
                continue;
            }
            for (int offset = 0; offset < lookBytes.capacity(); offset += Long.BYTES) {
                lookBytes.putLong(offset, (long) SharedWords.LONG.getOpaque(segment, LOOK_DATA + offset));
            }
            VarHandle.loadLoadFence();
            if (before != (long) SharedWords.LONG.getOpaque(segment, LOOK_SEQ)) {
                continue;
            }
            lookBytes.clear();
            out.ackOverrideEpoch = lookBytes.getLong();
            out.timestampNs = lookBytes.getLong();
            out.worldSerial = lookBytes.getInt();
            out.captureId = lookBytes.getInt();
            out.lookSerial = lookBytes.getInt();
            out.yaw = lookBytes.getFloat();
            out.pitch = lookBytes.getFloat();
            out.flags = lookBytes.getInt();
            return true;
        }
        return false;
    }

    @Override
    public synchronized void close() {
        if (!closed) {
            closed = true;
            memory.close();
        }
    }

    static final class StateSnapshot {
        int worldSerial;
        int flags;
        long tickId;
        long tickTimeNs;
        long overrideEpoch;
        int teleportEpoch;
        int hitBlockX;
        int hitBlockY;
        int hitBlockZ;
        double prevX;
        double prevY;
        double prevZ;
        double currX;
        double currY;
        double currZ;
        double mouseFactor;
        float prevEyeHeight;
        float currEyeHeight;
        float forcedYaw;
        float forcedPitch;
        float verticalFov;
        float aspectRatio;
        float mainHandSwing;
        float mainHandEquip = 1.0f;
        float offHandSwing;
        float offHandEquip = 1.0f;
        float useProgress;
        byte hitFace;
        byte useAction;
        long mainHandModelHash;
        long offHandModelHash;
        double eyeX;
        double eyeY;
        double eyeZ;
    }

    static final class LookSample {
        long ackOverrideEpoch;
        long timestampNs;
        int worldSerial;
        int captureId;
        int lookSerial;
        float yaw;
        float pitch;
        int flags;

        boolean active() {
            return (flags & LOOK_FLAG_ACTIVE) != 0;
        }
    }
}
