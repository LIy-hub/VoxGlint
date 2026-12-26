package dev.minecraftue.bridge;

import it.unimi.dsi.fastutil.ints.Int2ObjectOpenHashMap;
import it.unimi.dsi.fastutil.ints.IntOpenHashSet;
import it.unimi.dsi.fastutil.longs.Long2LongLinkedOpenHashMap;
import it.unimi.dsi.fastutil.longs.Long2LongMap;
import net.minecraft.world.level.biome.Biome;

import java.nio.ByteBuffer;
import java.util.BitSet;

/** Resolves and publishes resources for a single pending Voxy page on the stream worker. */
final class VoxyLodModels {
    private static final int MODELS_PER_SLOT = 8;
    private static final int REFERENCES_PER_SLOT = 256;
    private static final int BIOME_BITS = 9;
    private static final int BIOME_MASK = (1 << BIOME_BITS) - 1;
    private final BitSet sentModels = new BitSet();
    private final BitSet sentBindings = new BitSet();
    private final BitSet sentTints = new BitSet();
    private final Long2LongLinkedOpenHashMap references = new Long2LongLinkedOpenHashMap();
    private final Int2ObjectOpenHashMap<VoxyModelSnapshots.Model> pageModels = new Int2ObjectOpenHashMap<>();
    private final IntOpenHashSet requestedStates = new IntOpenHashSet();
    final VoxyModelSnapshots.Catalog catalog;

    VoxyLodModels(VoxyModelSnapshots.Catalog catalog) {
        this.catalog = catalog;
    }

    void beginPage() {
        references.clear();
        pageModels.clear();
    }

    void require(int state, int biome, long appearance, int biomeKey) {
        if ((ExternalLodEncoder.flags(appearance) & ExternalLodEncoder.GEOMETRY) == 0) return;
        long wireIds = (long) biomeKey << 32 | Integer.toUnsignedLong((int) appearance);
        references.put((long) state << BIOME_BITS | biome, wireIds);
    }

    int requestMissing() throws Throwable {
        requestedStates.clear();
        int waiting = -1;
        for (var entry : references.long2LongEntrySet()) {
            int state = state(entry);
            if (!requestedStates.add(state)) continue;
            var model = catalog.find(state);
            if (model != null) {
                pageModels.put(state, model);
                continue;
            }
            catalog.request(state);
            if (waiting < 0) waiting = state;
        }
        return waiting;
    }

    boolean publish(ExternalLodEncoder encoder, ExternalLodRing ring, BiomeLookup biome) throws Throwable {
        if (references.isEmpty()) return true;
        if (!encoder.flushDictionary(ring)) return false;
        if (!publishModels(encoder, ring)) return false;
        if (!publishBindings(encoder, ring)) return false;
        if (!publishTints(encoder, ring, biome)) return false;
        references.clear();
        return true;
    }

    private boolean publishModels(ExternalLodEncoder encoder, ExternalLodRing ring) throws Throwable {
        ByteBuffer slot = null;
        int count = 0;
        for (var entry : references.long2LongEntrySet()) {
            var model = requireModel(entry);
            if (sentModels.get(model.id())) continue;
            if (slot == null && (slot = encoder.startVoxyRecord(ring, ExternalLodEncoder.VOXY_MODEL)) == null) return false;
            ExternalLodEncoder.writeVoxyModel(slot, model);
            sentModels.set(model.id());
            if (++count == MODELS_PER_SLOT) {
                ExternalLodEncoder.publishVoxyRecord(ring, slot, count);
                return false;
            }
        }
        if (slot != null) ExternalLodEncoder.publishVoxyRecord(ring, slot, count);
        return true;
    }

    private boolean publishBindings(ExternalLodEncoder encoder, ExternalLodRing ring) {
        ByteBuffer slot = null;
        int count = 0;
        for (var entry : references.long2LongEntrySet()) {
            int blockKey = (int) entry.getLongValue();
            if (sentBindings.get(blockKey)) continue;
            if (slot == null && (slot = encoder.startVoxyRecord(ring, ExternalLodEncoder.VOXY_MODEL_BINDING)) == null) return false;
            slot.putInt(blockKey).putInt(requireModel(entry).id() + 1);
            sentBindings.set(blockKey);
            if (++count == REFERENCES_PER_SLOT) {
                ExternalLodEncoder.publishVoxyRecord(ring, slot, count);
                return false;
            }
        }
        if (slot != null) ExternalLodEncoder.publishVoxyRecord(ring, slot, count);
        return true;
    }

    private boolean publishTints(ExternalLodEncoder encoder, ExternalLodRing ring, BiomeLookup biome) throws Throwable {
        ByteBuffer slot = null;
        int count = 0;
        for (var entry : references.long2LongEntrySet()) {
            var model = requireModel(entry);
            int biomeKey = (int) (entry.getLongValue() >>> 32);
            int rawBiome = (int) entry.getLongKey() & BIOME_MASK;
            int index = (model.id() << BIOME_BITS) | rawBiome;
            if (!model.biomeTinted() || biomeKey == 0 || sentTints.get(index)) continue;
            if (slot == null && (slot = encoder.startVoxyRecord(ring, ExternalLodEncoder.VOXY_MODEL_TINT)) == null) return false;
            slot.putInt(model.id() + 1).putInt(biomeKey).putInt(model.tint(biome.lookup(rawBiome)));
            sentTints.set(index);
            if (++count == REFERENCES_PER_SLOT) {
                ExternalLodEncoder.publishVoxyRecord(ring, slot, count);
                return false;
            }
        }
        if (slot != null) ExternalLodEncoder.publishVoxyRecord(ring, slot, count);
        return true;
    }

    private VoxyModelSnapshots.Model requireModel(Long2LongMap.Entry entry) {
        var model = pageModels.get(state(entry));
        if (model == null) throw new IllegalStateException("Voxy model unavailable during publication");
        return model;
    }

    private static int state(Long2LongMap.Entry entry) { return (int) (entry.getLongKey() >>> BIOME_BITS); }

    interface BiomeLookup {
        Biome lookup(int nativeBiome) throws Throwable;
    }
}
