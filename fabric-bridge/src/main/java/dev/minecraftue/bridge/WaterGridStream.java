package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.SectionPos;
import net.minecraft.tags.BiomeTags;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.biome.Biomes;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.levelgen.Heightmap;
import net.minecraft.world.level.material.Fluid;
import net.minecraft.world.level.material.Fluids;

import java.nio.ByteBuffer;
import java.util.BitSet;
import java.util.Arrays;
import java.util.Iterator;
import java.util.IdentityHashMap;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.LinkedHashSet;
import java.util.Set;

/** Samples only dirty columns. Work on large newly loaded chunks spans client ticks. */
final class WaterGridStream {
    private static final int RADIUS = 9;
    private static final int COLS = 16 * 16;
    private static final long BUDGET_NS = 650_000L;
    private static final int SKY = 1 << 28, ICE = 1 << 29;
    private static final int OBSTACLE = 1 << 30, SATURATED = 1 << 31;
    private static final Direction[] SIDES = {Direction.WEST, Direction.EAST, Direction.NORTH, Direction.SOUTH};

    private static final class Tile {
        final BitSet dirty = new BitSet(COLS);
        final WaterGridColumn[] cells = new WaterGridColumn[COLS];
        boolean changed;
        boolean sent;
        int[] sites;

        void habitat(boolean nearby) {
            if (nearby == (sites != null)) return;
            sites = nearby ? new int[COLS * 2] : null;
            if (nearby) dirty.set(0, COLS);
            else changed |= sent; // Send ordinary 37 to retire old evidence.
        }
        boolean[] hasWater;
        boolean bubblesDirty = true;
        byte[] bubbles = new byte[0];

        Tile() {
            dirty.set(0, COLS);
        }

        void update(int column, WaterGridColumn data) {
            changed |= !data.equals(cells[column]);
            cells[column] = data;
            dirty.clear(column);
        }

        void refresh() {
            dirty.set(0, COLS);
            hasWater = null;
            bubblesDirty = true;
        }
    }

    private final Map<ChunkPos, Tile> tiles = new LinkedHashMap<>();
    private final Set<ChunkPos> invalid = new LinkedHashSet<>();
    private final Set<ChunkPos> invalidBubbles = new LinkedHashSet<>();
    private ChunkPos focus;
    private int radius;
    private boolean topology;
    // Client-thread, scene-local IDs. A hash of a registry name could alias unrelated fluids.
    private final Map<Fluid, Integer> groups = new IdentityHashMap<>();

    private boolean revisions;
    private boolean habitat;

    int enableHabitat(boolean negotiated) {
        habitat = topology && revisions && negotiated;
        return habitat ? WaterHabitatCodec.WORLD_FLAG : 0;
    }
    private final Map<SectionPos,Long> published = new java.util.HashMap<>();

    int beginScene(boolean enabled) { return beginScene(enabled,false); }

    int beginScene(boolean enabled, boolean tokens) {
        topology = enabled;
        revisions = enabled && tokens;
        return enabled ? WaterGridColumn.WORLD_TOPOLOGY | (revisions ? 16 : 0) : 0;
    }

    // Same client thread as terrain publication. A dirty section loses its
    // lease immediately, even when its next column samples are byte-identical.
    void sectionChanged(SectionPos section, long token) {
        if (!revisions) return;
        Long old = token == 0 ? published.remove(section) : published.put(section, token);
        if (token == 0 && old == null) return;
        Tile tile = tiles.get(section.chunk());
        if (tile != null && tile.sent) tile.changed = true;
    }

    int group(Fluid type) {
        if (!topology) return 0;
        Fluid source = McBlockShading.fluidSource(type);
        if (source == Fluids.WATER) return 1;
        return groups.computeIfAbsent(source, unused -> {
            if (groups.size() >= 65534) throw new IllegalStateException("Too many water grid fluid groups");
            return groups.size() + 2;
        });
    }

    void reset() {
        tiles.clear();
        invalid.clear();
        invalidBubbles.clear();
        groups.clear();
        published.clear();
        revisions = false;
        habitat = false;
        topology = false;
        focus = null;
    }

    private void markColumn(int x, int z) {
        ChunkPos chunk = new ChunkPos(x >> 4, z >> 4);
        Tile tile = tiles.get(chunk);
        if (tile != null) {
            tile.dirty.set((z & 15) * 16 + (x & 15));
            tile.hasWater = null;
            tile.bubblesDirty = true;
        }
    }

    void blockChanged(BlockPos pos) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                markColumn(pos.getX() + dx, pos.getZ() + dz);
            }
        }
    }

    // Moving or resizing the client chunk cache can evict chunks without a drop packet.
    void storageChanged(ClientLevel level) {
        for (var iterator = tiles.entrySet().iterator(); iterator.hasNext();) {
            var entry = iterator.next();
            Tile tile = entry.getValue();
            if ((!tile.sent && tile.hasWater == null && !tile.changed)
                    || McChunks.loaded(level.getChunkSource(), entry.getKey()) != null) continue;
            if (tile.sent) invalid.add(entry.getKey());
            if (tile.bubbles.length > 0) invalidBubbles.add(entry.getKey());
            iterator.remove();
            markBorder(entry.getKey());
        }
    }

    void chunkChanged(ChunkPos chunk, boolean dropped) {
        if (dropped) {
            Tile tile = tiles.remove(chunk);
            if (tile != null && tile.sent) invalid.add(chunk);
            if (tile != null && tile.bubbles.length > 0) invalidBubbles.add(chunk);
        } else if (focus != null && chunk.getChessboardDistance(focus) <= radius) {
            tiles.computeIfAbsent(chunk, unused -> new Tile()).refresh();
        }
        markBorder(chunk);
        if (habitat) {
            // Quart-biome selection can change two cells inside a neighbouring chunk.
            for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) {
                if (dx == 0 && dz == 0) continue;
                var neighbor = tiles.get(new ChunkPos(McWorld.x(chunk) + dx, McWorld.z(chunk) + dz));
                if (neighbor == null || neighbor.sites == null) continue;
                for (int z = dz < 0 ? 14 : 0; z < (dz > 0 ? 2 : 16); ++z)
                    neighbor.dirty.set(z * 16 + (dx < 0 ? 14 : 0), z * 16 + (dx > 0 ? 2 : 16));
            }
        }
    }

    private void markBorder(ChunkPos chunk) {
        int x = chunk.getMinBlockX(), z = chunk.getMinBlockZ();
        for (int i = -1; i <= 16; ++i) {
            markColumn(x - 1, z + i);
            markColumn(x + 16, z + i);
            markColumn(x + i, z - 1);
            markColumn(x + i, z + 16);
        }
    }

    void tick(LocalTransport.Connection connection, int scene, ClientLevel level, ChunkPos center, int viewDistance, FluidProfiles profiles) {
        if (!connection.canQueueTerrain()) return;
        long stop = System.nanoTime() + BUDGET_NS;
        int nextRadius = Math.min(RADIUS, Math.max(2, viewDistance));
        if (!center.equals(focus) || nextRadius != radius) {
            focus = center;
            radius = nextRadius;
            tiles.entrySet().removeIf(entry -> {
                if (entry.getKey().getChessboardDistance(center) <= radius) return false;
                if (entry.getValue().sent) invalid.add(entry.getKey());
                if (entry.getValue().bubbles.length > 0) invalidBubbles.add(entry.getKey());
                return true;
            });
            for (int ring = 0; ring <= radius; ++ring) {
                for (int dz = -ring; dz <= ring; ++dz) {
                    for (int dx = -ring; dx <= ring; ++dx) {
                        if (Math.max(Math.abs(dx), Math.abs(dz)) == ring) {
                            tiles.computeIfAbsent(new ChunkPos(McWorld.x(center) + dx, McWorld.z(center) + dz), unused -> new Tile());
                        }
                    }
                }
            }
        }

        boolean sendBubbles = connection.controlShm.supportsWaterBubbles();
        var bubbleRemoved = invalidBubbles.iterator();
        while (sendBubbles && bubbleRemoved.hasNext() && connection.canQueueTerrain() && System.nanoTime() < stop) {
            ChunkPos pos = bubbleRemoved.next();
            if (!WaterBubbleCapture.send(connection, scene, McWorld.x(pos), McWorld.z(pos), new byte[0])) return;
            bubbleRemoved.remove();
        }
        var removed = invalid.iterator();
        while (removed.hasNext() && connection.canQueueTerrain() && System.nanoTime() < stop) {
            ChunkPos pos = removed.next();
            ByteBuffer frame = BridgeWire.frame(BridgeWire.CHUNK_WATER_GRID, BridgeWire.CHUNK_WATER_GRID_BYTES)
                    .putInt(scene).putInt(McWorld.x(pos)).putInt(McWorld.z(pos));
            frame.position(frame.capacity());
            if (!connection.sendTerrain(frame.flip())) return;
            removed.remove();
        }

        PrecipitationGridStream.BiomeAt biomes = null;
        Iterator<Map.Entry<ChunkPos, Tile>> iterator = tiles.entrySet().iterator();
        while (iterator.hasNext() && connection.canQueueTerrain() && System.nanoTime() < stop) {
            var entry = iterator.next();
            ChunkPos pos = entry.getKey();
            Tile tile = entry.getValue();
            if (habitat) tile.habitat(pos.getChessboardDistance(center) <= 2);
            if (tile.dirty.isEmpty() && !tile.changed && (!sendBubbles || !tile.bubblesDirty)) continue;
            LevelChunk chunk = McChunks.loaded(level.getChunkSource(), pos);
            if (chunk == null) continue;
            if (sendBubbles && tile.dirty.isEmpty() && tile.bubblesDirty) {
                byte[] runs = WaterBubbleCapture.sample(level, chunk);
                if (!Arrays.equals(tile.bubbles, runs) && !WaterBubbleCapture.send(connection, scene, McWorld.x(pos), McWorld.z(pos), runs))
                    return;
                tile.bubbles = runs;
                tile.bubblesDirty = false;
            }
            if (tile.hasWater == null) {
                var sections = chunk.getSections();
                tile.hasWater = new boolean[sections.length];
                for (int i = 0; i < sections.length; ++i) {
                    tile.hasWater[i] = sections[i].maybeHas(state -> profiles.water(state.getFluidState()));
                }
                boolean anyWater = false;
                for (boolean wetSection : tile.hasWater) anyWater |= wetSection;
                if (!anyWater) {
                    for (int column = tile.dirty.nextSetBit(0); column >= 0; column = tile.dirty.nextSetBit(column + 1)) {
                        tile.update(column, WaterGridColumn.DRY);
                        if (tile.sites != null) tile.sites[column] = tile.sites[column + COLS] = 0;
                    }
                    tile.dirty.clear();
                }
            }
            for (int column = tile.dirty.nextSetBit(0); column >= 0; column = tile.dirty.nextSetBit(column + 1)) {
                tile.update(column, sample(level, chunk, tile.hasWater, column & 15, column >> 4, profiles));
                if (tile.sites != null) {
                    if (biomes == null) biomes = McBiomes.precipitation(level);
                    tile.changed |= WaterHabitatCapture.update(tile.sites, column, tile.cells[column], level, chunk, biomes);
                }
                if (System.nanoTime() >= stop) break;
            }
            if (tile.dirty.isEmpty() && tile.changed) {
                ByteBuffer frame = WaterGridColumn.frame(scene, McWorld.x(pos), McWorld.z(pos), tile.cells, topology,
                        revisions ? index -> published.getOrDefault(SectionPos.of(pos, McWorld.minSection(level) + index), 0L) : null);
                if (tile.sites != null)
                    frame = WaterHabitatCodec.frame(BridgeWire.CHUNK_WATER_HABITAT, frame, tile.sites);
                if (!connection.sendTerrain(frame)) return;
                tile.changed = false;
                tile.sent = true;
            }
        }
    }

    private WaterGridColumn sample(ClientLevel level, LevelChunk chunk, boolean[] hasWater, int lx, int lz, FluidProfiles profiles) {
        int minY = McWorld.minY(level);
        int x = chunk.getPos().getMinBlockX() + lx, z = chunk.getPos().getMinBlockZ() + lz;
        int topY = chunk.getHeight(Heightmap.Types.MOTION_BLOCKING, lx, lz);
        WaterGridColumn result = WaterGridColumn.DRY;
        int ceiling = topY;
        BlockPos.MutableBlockPos cursor = new BlockPos.MutableBlockPos();
        for (int section = Math.min(hasWater.length - 1, (topY - minY) >> 4); section >= 0; --section) {
            if (!hasWater[section]) continue;
            int baseY = minY + 16 * section;
            for (int y = Math.min(ceiling, baseY + 15); y >= baseY; --y) {
                var block = chunk.getBlockState(cursor.set(x, y, z));
                // Static block proxies occlude surfaces above/below, but cannot supply a
                // transport cell, opening or depth sample without an actual FluidState.
                var fluid = block.getFluidState();
                if (!profiles.water(fluid)) continue;
                BlockPos pos = cursor.immutable();
                if (profiles.water(profiles.at(chunk,pos.above()))) continue;
                float[] corners = WaterCapture.corners(level, pos, fluid, profiles);
                float height = (float) WaterCapture.surfaceHeight(corners, 0.5, 0.5);
                var shape = block.getCollisionShape(level, pos);
                boolean blocked = !shape.isEmpty();
                if (blocked && shape.toAabbs().stream().anyMatch(box -> box.maxY >= height && box.minY <= height
                        && box.minX <= 0.5 && box.maxX >= 0.5 && box.minZ <= 0.5 && box.maxZ >= 0.5)) continue;

                int flags = WaterGridColumn.KNOWN | WaterGridColumn.PRESENT;
                int group = group(fluid.getType()), open = 0;
                if (y == topY) flags |= SKY;
                // The displacement guard needs every object in the two-block vertical
                // neighborhood, including waterlogged plants with an empty collision shape.
                // Keep the same column record and flag used by the renderer's wind fetch.
                if (blocked || !block.is(Blocks.WATER) || !fluid.isSource()
                        || !chunk.getBlockState(pos.below()).is(Blocks.WATER)
                        || !chunk.getBlockState(pos.below(2)).is(Blocks.WATER)
                        || !chunk.getBlockState(pos.above()).isAir()
                        || !chunk.getBlockState(pos.above(2)).isAir()
                        || Math.abs(corners[1] - corners[0]) > 0.00001f
                        || Math.abs(corners[2] - corners[0]) > 0.00001f
                        || Math.abs(corners[3] - corners[0]) > 0.00001f
                        || fluid.getFlow(level, pos).horizontalDistanceSqr() > 1e-12) flags |= OBSTACLE;
                for (int side = 0; side < SIDES.length; ++side) {
                    BlockPos near = pos.relative(SIDES[side]);
                    var neighbor = ((near.getX() ^ x) >> 4) == 0 && ((near.getZ() ^ z) >> 4) == 0
                            ? chunk : McChunks.loaded(level.getChunkSource(), near.getX() >> 4, near.getZ() >> 4);
                    if (neighbor == null) {
                        if (topology) flags |= OBSTACLE;
                        continue;
                    }
                    var adjacent = neighbor.getBlockState(near);
                    if (WaterCapture.isIce(adjacent) || WaterCapture.isIce(neighbor.getBlockState(near.above()))) flags |= ICE;
                    boolean collision = !adjacent.getCollisionShape(level, near).isEmpty();
                    if (collision) flags |= OBSTACLE;
                    if (topology && !blocked && !collision) {
                        var other = adjacent.getFluidState();
                        if (profiles.water(other) && group == group(other.getType())
                                && !profiles.water(profiles.at(neighbor, near.above()))) open |= 1 << side;
                    }
                }
                if (WaterCapture.isIce(chunk.getBlockState(pos.above()))) flags |= ICE;
                int depth = 1;
                while (depth < 32 && y - depth >= minY) {
                    var below = chunk.getFluidState(cursor.set(x, y - depth, z));
                    if (!profiles.water(below) || (topology && group != group(below.getType()))) break;
                    ++depth;
                }
                if (depth > 31) flags |= SATURATED;
                int fixedHeight = (y - minY) * 64 + Math.round(height * 64);
                int optical = opticalPreset(level, pos);
                int cell = flags | fixedHeight / 64 | (fixedHeight % 64) << 11 | Math.min(depth, 31) << 17 | optical << 22;
                result = result == WaterGridColumn.DRY
                        ? new WaterGridColumn(cell, group, open, 0, 0, 0, false)
                        : result.withLower(cell, group, open);
                if (!topology || result.overflow()) return result;
                // Do not rescan the same contiguous run, even when it crosses a section.
                ceiling = y - depth;
                y = ceiling + 1;
            }
        }
        return result;
    }

    private static int opticalPreset(ClientLevel level, BlockPos pos) {
        var biome = level.getBiome(pos);
        if (biome.is(Biomes.SWAMP) || biome.is(Biomes.MANGROVE_SWAMP) || biome.is(BiomeTags.HAS_SWAMP_HUT)) return 1;
        if (biome.is(Biomes.WARM_OCEAN) || biome.is(Biomes.LUKEWARM_OCEAN) || biome.is(Biomes.DEEP_LUKEWARM_OCEAN)) return 2;
        if (biome.is(BiomeTags.IS_OCEAN)) return 3;
        if (biome.is(BiomeTags.IS_RIVER)) return 4;
        return 0;
    }
}
