package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import org.slf4j.Logger;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.function.Supplier;

/** Observes block edits and their successful writes in the local integrated server. */
public final class DirtyChunkSaves {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final long QUIET_NS = 750_000_000L;
    private static final long MAX_WAIT_NS = 1_000_000_000L;
    private static Scene scene;

    private DirtyChunkSaves() {}

    private static final class Scene {
        final ServerLevel level;
        final int epoch;
        final byte[] dimension;
        final Map<ChunkPos, Long> edits = new HashMap<>();
        final Map<CompoundTag, TrackedSave> writes = new IdentityHashMap<>();
        final LinkedHashSet<ChunkPos> saved = new LinkedHashSet<>();
        long revision;
        long firstSaved;
        long lastSaved;

        Scene(ServerLevel level, int epoch) {
            this.level = level;
            this.epoch = epoch;
            this.dimension = McWorld.id(level.dimension()).toString().getBytes(StandardCharsets.UTF_8);
        }
    }

    static synchronized void select(ServerLevel level, int epoch) {
        scene = level == null ? null : new Scene(level, epoch);
    }

    public static synchronized void edit(ServerLevel level, ChunkPos pos) {
        if (scene != null && level == scene.level && inRange(pos)) scene.edits.put(pos, ++scene.revision);
    }

    private static boolean inRange(ChunkPos pos) {
        return Math.abs((long) McWorld.x(pos)) <= BridgeWire.MAX_DIRTY_CHUNK_COORD
                && Math.abs((long) McWorld.z(pos)) <= BridgeWire.MAX_DIRTY_CHUNK_COORD;
    }

    public static synchronized TrackedSave track(ServerLevel level, ChunkPos pos, Supplier<CompoundTag> supplier) {
        Long revision = scene == null || level != scene.level ? null : scene.edits.get(pos);
        return revision == null ? null : new TrackedSave(scene, pos, revision, supplier);
    }

    public static final class TrackedSave implements Supplier<CompoundTag> {
        private final Scene owner;
        private final ChunkPos pos;
        private final long revision;
        private final Supplier<CompoundTag> source;
        private CompoundTag encoded;

        private TrackedSave(Scene owner, ChunkPos pos, long revision, Supplier<CompoundTag> source) {
            this.owner = owner;
            this.pos = pos;
            this.revision = revision;
            this.source = source;
        }

        @Override
        public CompoundTag get() {
            CompoundTag tag = source.get();
            synchronized (DirtyChunkSaves.class) {
                if (tag != null && scene == owner) {
                    encoded = tag;
                    owner.writes.put(tag, this);
                }
            }
            return tag;
        }

        public void release() {
            synchronized (DirtyChunkSaves.class) {
                if (encoded != null) owner.writes.remove(encoded, this);
                encoded = null;
            }
        }

        public void flushed() {
            synchronized (DirtyChunkSaves.class) {
                if (scene != owner) return;
                long now = System.nanoTime();
                if (owner.saved.isEmpty()) owner.firstSaved = now;
                owner.saved.add(pos);
                owner.lastSaved = now;
                owner.edits.remove(pos, revision);
            }
        }
    }

    public static synchronized TrackedSave written(ChunkPos pos, CompoundTag tag) {
        if (scene == null || tag == null) return null;
        TrackedSave save = scene.writes.remove(tag);
        return save != null && save.pos.equals(pos) ? save : null;
    }

    static void publish(LocalTransport.Connection connection, int epoch) {
        Scene owner;
        List<ChunkPos> batch = new ArrayList<>(BridgeWire.MAX_DIRTY_CHUNK_BATCH);
        synchronized (DirtyChunkSaves.class) {
            owner = scene;
            if (owner == null || owner.epoch != epoch || owner.saved.isEmpty()) return;
            long now = System.nanoTime();
            if (now - owner.lastSaved < QUIET_NS && now - owner.firstSaved < MAX_WAIT_NS) return;
            var saved = owner.saved.iterator();
            while (saved.hasNext() && batch.size() < BridgeWire.MAX_DIRTY_CHUNK_BATCH) {
                batch.add(saved.next());
                saved.remove();
            }
        }
        if (!connection.sendTerrain(encode(epoch, owner.dimension, batch))) {
            synchronized (DirtyChunkSaves.class) {
                if (scene == owner) owner.saved.addAll(batch);
            }
            return;
        }
        LOGGER.info("VoxGlint DirtyChunkBatch saved: epoch={} dimension={} columns={}",
                Integer.toUnsignedString(epoch), McWorld.id(owner.level.dimension()), batch);
    }

    static ByteBuffer encode(int epoch, byte[] dimension, List<ChunkPos> batch) {
        ByteBuffer frame = BridgeWire.frame(BridgeWire.DIRTY_CHUNK_BATCH,
                BridgeWire.DIRTY_CHUNK_HEADER_BYTES + dimension.length + batch.size() * 8);
        frame.putInt(epoch).put((byte) 1).putShort((short) dimension.length).putShort((short) batch.size());
        frame.put(dimension);
        for (ChunkPos pos : batch) frame.putInt(McWorld.x(pos)).putInt(McWorld.z(pos));
        return frame.flip();
    }
}
