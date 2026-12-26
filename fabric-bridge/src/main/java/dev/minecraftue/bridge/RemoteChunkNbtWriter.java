package dev.minecraftue.bridge;

import net.minecraft.core.Holder;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.nbt.ListTag;
import net.minecraft.nbt.NbtIo;
import net.minecraft.nbt.StringTag;
import net.minecraft.resources.Identifier;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.Property;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.PalettedContainerRO;
import net.minecraft.world.level.chunk.storage.RegionFile;
import net.minecraft.world.level.chunk.storage.RegionFileVersion;

import java.io.IOException;
import java.nio.file.Path;
import java.util.LinkedHashMap;
import java.util.List;

/** Owns detached snapshots and region handles on the cache worker. */
final class RemoteChunkNbtWriter implements AutoCloseable {
    private static final int MAX_OPEN_REGIONS = 16;
    private static final RegionFileVersion LZ4 = RegionFileVersion.fromId(4);
    private static final RegionFileVersion COMPRESSION = LZ4 != null ? LZ4 : RegionFileVersion.VERSION_DEFLATE;

    // The section is copied here on the client thread and is only read thereafter.
    static final class Section {
        private final LevelChunkSection blocksAndBiomes;
        private final byte[] skyLight;
        private final byte[] blockLight;

        Section(LevelChunkSection section, DataLayer skyLight, DataLayer blockLight) {
            this.blocksAndBiomes = McWorld.snapshot(section);
            this.skyLight = copyLight(skyLight);
            this.blockLight = copyLight(blockLight);
        }

        private static byte[] copyLight(DataLayer light) {
            return light == null || light.isEmpty() ? null : light.copy().getData();
        }
    }

    record Snapshot(ChunkPos pos, int minSectionY, int dataVersion, List<Section> sections) {
        Snapshot {
            sections = List.copyOf(sections);
            if (dataVersion < 2825 || minSectionY < Byte.MIN_VALUE
                    || minSectionY + sections.size() - 1 > Byte.MAX_VALUE) {
                throw new IllegalArgumentException("Unsupported Anvil snapshot version or section height");
            }
        }
    }

    private final LinkedHashMap<Path, RegionFile> regions = new LinkedHashMap<>(16, 0.75f, true);

    static Path regionDirectory(Path saveRoot, Identifier dimension) {
        if (dimension.getNamespace().matches("\\.{1,2}")) throw new IllegalArgumentException("Invalid dimension namespace");
        Path directory = saveRoot.resolve("dimensions").resolve(dimension.getNamespace());
        for (String part : dimension.getPath().split("/", -1)) {
            if (part.isEmpty() || part.equals(".") || part.equals("..")) {
                throw new IllegalArgumentException("Invalid dimension path: " + dimension);
            }
            directory = directory.resolve(part);
        }
        return directory.resolve("region");
    }

    static Path regionPath(Path regionDirectory, ChunkPos pos) {
        return regionDirectory.resolve("r." + pos.getRegionX() + "." + pos.getRegionZ() + ".mca");
    }

    static Path externalChunkPath(Path regionDirectory, ChunkPos pos) {
        return regionDirectory.resolve("c." + McWorld.x(pos) + "." + McWorld.z(pos) + ".mcc");
    }

    void closeRegion(Path path) throws IOException {
        RegionFile region = regions.remove(path);
        if (region != null) flushAndClose(region);
    }

    void write(Path directory, McRegionFiles files, McPalettes factory, Snapshot snapshot) throws IOException {
        CompoundTag tag = encode(factory, snapshot);
        Path path = regionPath(directory, snapshot.pos());
        RegionFile region = regions.get(path);
        if (region == null) {
            if (regions.size() == MAX_OPEN_REGIONS) flushAndClose(OrderedEntries.removeFirst(regions));
            region = files.open(path, directory, COMPRESSION);
            regions.put(path, region);
        }
        try (var stream = region.getChunkDataOutputStream(snapshot.pos())) {
            NbtIo.write(tag, stream);
        }
        region.flush();
    }

    private static CompoundTag encode(McPalettes factory, Snapshot snapshot) {
        CompoundTag tag = new CompoundTag();
        tag.putInt("DataVersion", snapshot.dataVersion());
        tag.putInt("xPos", McWorld.x(snapshot.pos()));
        tag.putInt("zPos", McWorld.z(snapshot.pos()));
        ListTag sections = new ListTag();
        int sectionY = snapshot.minSectionY();
        for (Section section : snapshot.sections()) {
            CompoundTag entry = new CompoundTag();
            entry.putByte("Y", (byte) sectionY++);
            entry.put("block_states", blockStates(factory.blocks(section.blocksAndBiomes)));
            entry.put("biomes", biomes(factory.biomes(section.blocksAndBiomes)));
            if (section.skyLight != null) entry.putByteArray("SkyLight", section.skyLight);
            if (section.blockLight != null) entry.putByteArray("BlockLight", section.blockLight);
            sections.add(entry);
        }
        tag.put("sections", sections);
        return tag;
    }

    private static CompoundTag blockStates(PalettedContainerRO.PackedData<BlockState> packed) {
        ListTag palette = new ListTag();
        for (BlockState state : packed.paletteEntries()) {
            CompoundTag entry = new CompoundTag();
            entry.putString("Name", BuiltInRegistries.BLOCK.getKey(state.getBlock()).toString());
            if (!state.getProperties().isEmpty()) {
                CompoundTag properties = new CompoundTag();
                for (Property<?> property : state.getProperties()) {
                    properties.putString(property.getName(), propName(property, state));
                }
                entry.put("Properties", properties);
            }
            palette.add(entry);
        }
        return paletteTag(packed, palette);
    }

    private static <T extends Comparable<T>> String propName(Property<T> property, BlockState state) {
        return property.getName(state.getValue(property));
    }

    private static CompoundTag biomes(PalettedContainerRO.PackedData<Holder<Biome>> packed) {
        ListTag palette = new ListTag();
        for (Holder<Biome> biome : packed.paletteEntries()) {
            palette.add(StringTag.valueOf(McWorld.id(biome.unwrapKey().orElseThrow()).toString()));
        }
        return paletteTag(packed, palette);
    }

    private static CompoundTag paletteTag(PalettedContainerRO.PackedData<?> packed, ListTag palette) {
        CompoundTag tag = new CompoundTag();
        tag.put("palette", palette);
        if (palette.size() > 1) packed.storage().ifPresent(data -> tag.putLongArray("data", data.toArray()));
        return tag;
    }

    @Override
    public void close() throws IOException {
        IOException failure = null;
        while (!regions.isEmpty()) {
            try {
                flushAndClose(OrderedEntries.removeFirst(regions));
            } catch (IOException exception) {
                if (failure == null) failure = exception;
                else failure.addSuppressed(exception);
            }
        }
        if (failure != null) throw failure;
    }

    private static void flushAndClose(RegionFile region) throws IOException {
        try (region) {
            region.flush();
        }
    }
}
