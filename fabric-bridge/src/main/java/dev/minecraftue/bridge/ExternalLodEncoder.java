package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;

import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.tags.FluidTags;
import net.minecraft.world.level.block.LiquidBlock;
import net.minecraft.world.level.block.RenderShape;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.Property;

final class ExternalLodEncoder {
    static final int RECORD_BYTES = 48;
    static final int CONFIGURE = 1;
    static final int DICTIONARY = 2;
    static final int UPSERT = 3;
    static final int REMOVE = 4;
    static final int VOXY_MODEL = 5;
    static final int VOXY_MODEL_BINDING = 6;
    static final int VOXY_MODEL_TINT = 7;
    static final int BUILTIN = 0;
    static final int VOXY = 1;
    static final int DH = 2;
    static final int GEOMETRY = 1;
    static final int WATER = 2;
    static final int SOLID_FOR_FLUID_CORNERS = 4;
    static final int CONFIGURE_FLUID_CORNERS = 1;
    static final int CONFIGURE_VOXY_MODELS = 2;
    static final int VOXY_MODEL_BYTES = 44 + VoxyModelSnapshots.TEXTURE_BYTES;
    static final int DB = 1;
    static final int DIRTY = 2;
    static final int NO_COVERAGE = 0xffff;
    static final int SOURCE_WATER_TOP = (int) (WaterCapture.SOURCE_SURFACE_HEIGHT * 4096);
    private static final int SPAN_BYTES = 16;

    private final ByteBuffer page = ByteBuffer.allocate(ExternalLodRing.SLOT_BYTES).order(ByteOrder.LITTLE_ENDIAN);
    private final Map<BlockState, Long> states = new IdentityHashMap<>();
    private final Map<String, Integer> blockKeys = new HashMap<>();
    private final Map<String, Integer> biomes = new HashMap<>();
    private final List<DictionaryEntry> newEntries = new ArrayList<>();
    private final boolean negotiatedFluidCorners;
    private final boolean negotiatedVoxyModels;
    private int scene;
    private int epoch;
    private int source;
    private int configureFlags;
    private int spanFlagsMask;
    private long revision;
    private int pageColumns;
    private int pageHeight;
    private int columnStart;
    private int spans;
    private int lastEnd;
    private long columns;
    private long uncovered;

    ExternalLodEncoder(long capabilities) {
        long required = ControlSharedMemory.CAP_EXTERNAL_LOD_SHM | ControlSharedMemory.CAP_EXTERNAL_LOD_FLUID_CORNERS;
        negotiatedFluidCorners = (capabilities & required) == required;
        negotiatedVoxyModels = supportsVoxyModels(capabilities);
    }

    static boolean supportsVoxyModels(long capabilities) {
        long required = ControlSharedMemory.CAP_EXTERNAL_LOD_SHM | ControlSharedMemory.CAP_EXTERNAL_LOD_VOXY_MODELS;
        return (capabilities & required) == required;
    }

    void beginEpoch(int scene, int epoch, int source) {
        beginEpoch(scene, epoch, source, false);
    }

    void beginEpoch(int scene, int epoch, int source, boolean models) {
        this.scene = scene;
        this.epoch = epoch;
        this.source = source;
        boolean fluidCorners = negotiatedFluidCorners && source != BUILTIN;
        configureFlags = fluidCorners ? CONFIGURE_FLUID_CORNERS : 0;
        if (models && negotiatedVoxyModels && source == VOXY) configureFlags |= CONFIGURE_VOXY_MODELS;
        spanFlagsMask = GEOMETRY | WATER | (fluidCorners ? SOLID_FOR_FLUID_CORNERS : 0);
        revision = 0;
        page.clear().limit(0);
        states.clear();
        blockKeys.clear();
        biomes.clear();
        newEntries.clear();
    }

    boolean configure(ExternalLodRing ring, String dimension, int minY, int height, int radius) {
        byte[] dimensionBytes = keyBytes(dimension);
        ByteBuffer slot = ring.claim();
        if (slot == null) return false;
        header(slot, CONFIGURE, source, 0, configureFlags, 0, 0, minY, 0, 0, 0, height, 0, radius);
        slot.putShort((short) dimensionBytes.length).putShort((short) 0).put(dimensionBytes);
        publish(ring, slot);
        return true;
    }

    private void header(ByteBuffer out, int kind, int source, int detail, int flags, long recordRevision,
                        int x, int y, int z, int width, int depth, int height, int entries, int aux) {
        out.putInt(0).put((byte) kind).put((byte) source).put((byte) detail).put((byte) flags)
                .putInt(scene).putInt(epoch).putLong(recordRevision).putInt(x).putInt(y).putInt(z)
                .putShort((short) width).putShort((short) depth).putShort((short) height).putShort((short) entries)
                .putInt(aux);
    }

    void startPage(int kind, int detail, int flags, int x, int y, int z, int width, int depth, int height, int aux) {
        if ((kind != UPSERT && kind != REMOVE) || detail < 0 || detail > 30 || height <= 0
                || height > BridgeWire.MAX_HEIGHT || (flags & ~(DB | DIRTY)) != 0) {
            throw new IllegalArgumentException("Invalid external LOD page geometry");
        }
        page.clear();
        header(page, kind, source, detail, flags, 0, x, y, z, width, depth, height, 0, aux);
        pageColumns = kind == UPSERT ? width * depth : 0;
        pageHeight = height;
        columnStart = -1;
    }

    void startColumn() {
        if (pageColumns == 0 || columnStart != -1) throw new IllegalStateException("Unexpected external LOD column");
        columnStart = page.position();
        page.putShort((short) 0);
        spans = lastEnd = 0;
    }

    void span(int begin, int end, long appearance, int biome, int light) {
        if (columnStart == -1 || begin < lastEnd || end <= begin || end > pageHeight || (light & ~255) != 0
                || page.remaining() < SPAN_BYTES) {
            throw new IllegalArgumentException("Invalid external LOD span " + begin + ".." + end + "/" + pageHeight);
        }
        lastEnd = end;
        spans++;
        page.putShort((short) begin).putShort((short) end).putInt((int) appearance).putInt(biome)
                .put((byte) light).put((byte) (flags(appearance) & spanFlagsMask)).putShort((short) waterTop(appearance));
    }

    void endColumn(boolean covered) {
        if (columnStart == -1 || (!covered && spans != 0)) {
            throw new IllegalStateException("Invalid external LOD coverage");
        }
        columns++;
        if (!covered) uncovered++;
        page.putShort(columnStart, (short) (covered ? spans : NO_COVERAGE));
        pageColumns--;
        columnStart = -1;
    }

    void finishPage() {
        if (pageColumns != 0 || columnStart != -1) throw new IllegalStateException("Incomplete external LOD page");
        page.flip();
    }

    void discardPage() {
        page.clear().limit(0);
    }

    boolean pendingPage() {
        return page.hasRemaining();
    }

    int pendingPageBytes() { return page.remaining(); }

    boolean publishPage(ExternalLodRing ring) {
        if (!pendingPage()) throw new IllegalStateException("No external LOD page to publish");
        if (!flushDictionary(ring)) return false;
        ByteBuffer slot = ring.claim();
        if (slot == null) return false;
        slot.put(page);
        slot.putLong(16, ++revision);
        publish(ring, slot);
        return true;
    }

    ByteBuffer startVoxyRecord(ExternalLodRing ring, int kind) {
        if ((configureFlags & CONFIGURE_VOXY_MODELS) == 0 || kind < VOXY_MODEL || kind > VOXY_MODEL_TINT) {
            throw new IllegalStateException("Voxy model records were not negotiated");
        }
        ByteBuffer slot = ring.claim();
        if (slot != null) header(slot, kind, VOXY, 0, 0, ++revision, 0, 0, 0, 0, 0, 0, 0, 0);
        return slot;
    }

    static void writeVoxyModel(ByteBuffer slot, VoxyModelSnapshots.Model model) throws Throwable {
        slot.putInt(model.id() + 1).putInt(model.flags()).putLong(model.metadata())
                .putInt(model.biomeTinted() ? 0 : model.nativeTint());
        for (int face = 0; face < VoxyModelSnapshots.FACE_COUNT; face++) slot.putInt(model.face(face));
        slot.put(model.textureMips());
    }

    static void publishVoxyRecord(ExternalLodRing ring, ByteBuffer slot, int count) {
        if (count <= 0 || count > 0xffff) throw new IllegalArgumentException("Invalid Voxy model record count");
        slot.putShort(42, (short) count);
        publish(ring, slot);
    }

    boolean flushDictionary(ExternalLodRing ring) {
        if (newEntries.isEmpty()) return true;
        int sent = 0;
        while (sent < newEntries.size()) {
            ByteBuffer slot = ring.claim();
            if (slot == null) break;
            header(slot, DICTIONARY, source, 0, 0, ++revision, 0, 0, 0, 0, 0, 0, 0, 0);
            int start = sent;
            while (sent < newEntries.size() && sent - start < 0xffff) {
                DictionaryEntry entry = newEntries.get(sent);
                if (slot.remaining() < 8 + entry.key.length) break;
                slot.putInt(entry.id).put(entry.type).put((byte) 0).putShort((short) entry.key.length).put(entry.key);
                sent++;
            }
            slot.putShort(42, (short) (sent - start));
            publish(ring, slot);
        }
        newEntries.subList(0, sent).clear();
        return newEntries.isEmpty();
    }

    private static void publish(ExternalLodRing ring, ByteBuffer slot) {
        slot.putInt(0, slot.position());
        ring.commit(slot);
    }

    long appearance(BlockState state) {
        Long previous = states.get(state);
        if (previous != null) return previous;
        String key = stateKey(state);
        int id = key.equals("minecraft:air") ? 0 : dictionaryId(blockKeys, key, (byte) 0);
        var fluid = state.getFluidState();
        boolean water = !fluid.isEmpty() && fluid.is(FluidTags.WATER);
        boolean geometry = !state.isAir()
                && (state.getRenderShape() != RenderShape.INVISIBLE || (!fluid.isEmpty() && !water))
                && !(water && state.getBlock() instanceof LiquidBlock);
        boolean solid = (spanFlagsMask & SOLID_FOR_FLUID_CORNERS) != 0 && !water && state.isSolid();
        int waterTop = water ? BridgeMath.clamp(Math.round(WaterCapture.exposedHeight(fluid) * 4096), 1, 4096) : 0;
        int flags = (geometry ? GEOMETRY : 0) | (water ? WATER : 0) | (solid ? SOLID_FOR_FLUID_CORNERS : 0);
        long value = appearance(id, flags, waterTop);
        states.put(state, value);
        return value;
    }

    static String stateKey(BlockState state) {
        String block = McWorld.id(BuiltInRegistries.BLOCK.getResourceKey(state.getBlock())
                .orElseThrow(() -> new IllegalArgumentException("Unregistered external LOD block state " + state))).toString();
        if (state.getProperties().isEmpty()) return block;
        StringBuilder key = new StringBuilder(block).append('[');
        for (var property : state.getProperties().stream().sorted(java.util.Comparator.comparing(Property::getName)).toList()) {
            appendProperty(key, state, property);
        }
        key.setCharAt(key.length() - 1, ']');
        return key.toString();
    }

    private static <T extends Comparable<T>> void appendProperty(StringBuilder key, BlockState state, Property<T> p) {
        key.append(p.getName()).append('=').append(p.getName(state.getValue(p))).append(',');
    }

    int biome(String key) {
        return key == null ? 0 : dictionaryId(biomes, key, (byte) 1);
    }

    private int dictionaryId(Map<String, Integer> index, String key, byte type) {
        Integer previous = index.get(key);
        if (previous != null) return previous;
        byte[] bytes = keyBytes(key);
        int id = index.size() + 1;
        index.put(key, id);
        newEntries.add(new DictionaryEntry(id, type, bytes));
        return id;
    }

    private static byte[] keyBytes(String key) {
        byte[] bytes = key.getBytes(StandardCharsets.UTF_8);
        if (bytes.length == 0 || bytes.length > BridgeWire.MAX_CLIPMAP_KEY_BYTES || key.indexOf(0) != -1) {
            throw new IllegalArgumentException("Invalid external LOD resource key " + key);
        }
        return bytes;
    }

    static long appearance(int state, int flags, int waterTop) {
        return Integer.toUnsignedLong(state) | (long) flags << 32 | (long) waterTop << 40;
    }

    static int flags(long appearance) { return (int) (appearance >>> 32) & 255; }
    static int waterTop(long appearance) { return (int) (appearance >>> 40); }
    long columns() { return columns; }
    long uncovered() { return uncovered; }

    private record DictionaryEntry(int id, byte type, byte[] key) {}
}
