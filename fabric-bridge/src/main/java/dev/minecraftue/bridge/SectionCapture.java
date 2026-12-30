package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.QuadInstance;
import it.unimi.dsi.fastutil.ints.IntArrayList;
import net.minecraft.client.renderer.block.BlockQuadOutput;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.block.dispatch.BlockStateModelPart;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.SectionPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.tags.BlockTags;
import net.minecraft.tags.FluidTags;
import net.minecraft.world.level.BlockGetter;
import net.minecraft.world.level.block.AbstractFurnaceBlock;
import net.minecraft.world.level.block.AmethystClusterBlock;
import net.minecraft.world.level.block.BambooSaplingBlock;
import net.minecraft.world.level.block.BaseRailBlock;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.CandleBlock;
import net.minecraft.world.level.block.CandleCakeBlock;
import net.minecraft.world.level.block.DoorBlock;
import net.minecraft.world.level.block.EndRodBlock;
import net.minecraft.world.level.block.FenceBlock;
import net.minecraft.world.level.block.FenceGateBlock;
import net.minecraft.world.level.block.GrowingPlantBlock;
import net.minecraft.world.level.block.HalfTransparentBlock;
import net.minecraft.world.level.block.HangingRootsBlock;
import net.minecraft.world.level.block.LanternBlock;
import net.minecraft.world.level.block.LeavesBlock;
import net.minecraft.world.level.block.RenderShape;
import net.minecraft.world.level.block.SeaPickleBlock;
import net.minecraft.world.level.block.SporeBlossomBlock;
import net.minecraft.world.level.block.SugarCaneBlock;
import net.minecraft.world.level.block.TorchBlock;
import net.minecraft.world.level.block.TrapDoorBlock;
import net.minecraft.world.level.block.VegetationBlock;
import net.minecraft.world.level.block.VineBlock;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.material.FluidState;
import net.minecraft.world.phys.shapes.BooleanOp;
import net.minecraft.world.phys.shapes.Shapes;
import net.minecraft.world.phys.shapes.VoxelShape;
import net.minecraft.world.phys.Vec3;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;

/** Records the semantics of the vertices emitted by one invocation of the vanilla section compiler. */
public final class SectionCapture {
    private static final ThreadLocal<SectionCapture> ACTIVE = new ThreadLocal<>();
    private static final int UNCLASSIFIED = -2;
    private static final int NATIVE = -1;
    static final int BUCKET_MASK = BridgeWire.FACE_INDEX_MASK;
    private static final int BUCKET_BITS = 12;
    private static final int ENTRY_MASK = (1 << BUCKET_BITS) - 1;
    private static final int VEGETATION_BIT = BridgeWire.FACE_VEGETATION;
    static final int MATERIAL_LIGHT_BIT = 1 << 6; // Local capture metadata, stripped by the wire encoder.
    private static final int FACE_SOURCE = 1 << 6;
    private static final int FACE_MASK = FACE_SOURCE - 1;
    private static final int COVERED_FACE = 1 << 7;
    // Standard single-face light record. BridgeEnvironment uses this palette entry for the soft point proxy.
    private static final int SCULK_LIGHT_RGB = 0x16C8D8;
    private static final Direction[] FACES = Direction.values();
    // Neighbor volume spanned by the renderer's 0.20-block IES light offset, in wire face order.
    private static final VoxelShape[] LIGHT_COVER_VOLUMES = {
            Shapes.box(0, 0.80, 0, 1, 1, 1), Shapes.box(0, 0, 0, 1, 0.20, 1),
            Shapes.box(0, 0, 0.80, 1, 1, 1), Shapes.box(0, 0, 0, 1, 1, 0.20),
            Shapes.box(0.80, 0, 0, 1, 1, 1), Shapes.box(0, 0, 0, 0.20, 1, 1)
    };
    private final IntArrayList[] runs = new IntArrayList[McLayers.COUNT];
    private final IntArrayList lights = new IntArrayList();
    private final Map<Identifier, TerrainEmission.Color> emissionColors;
    private final Map<Integer, List<SurfaceEmission.Patch>> surfaceLights = new HashMap<>();
    private SculkCluster[] sculkClusters;
    private BlockPos.MutableBlockPos sculkNeighbor;
    private boolean sculkClusterEmitter;
    private boolean materialLights;
    private boolean textureEmission;
    private boolean mineralGlow;
    private int emissionMode;
    private int surfaceLevel;
    private final IdentityHashMap<BlockStateModelPart, Boolean> emittingParts = new IdentityHashMap<>();
    private Boolean modelHasEmitter;
    private record LavaRun(int firstQuad, int source) {}
    @SuppressWarnings("unchecked")
    private final List<LavaRun>[] lavaRuns = new List[McLayers.COUNT];
    private static final Identifier LAVA_STILL = McResources.vanilla("block/lava_still");
    private static final Identifier LAVA_FLOW = McResources.vanilla("block/lava_flow");
    private boolean materialEmitterFace;
    private boolean smallEmitter;
    private boolean litCandleCake;
    private List<SurfaceEmission.Patch> cakeSurfacePatches;
    private Boolean fixtureBody;
    FluidProfiles profiles = FluidProfiles.EMPTY;
    FluidRuns fluidRuns;
    boolean lavaFaces;
    boolean exportLavaFlow;
    private LavaFlow lavaFlow;

    private final java.util.BitSet lavaLights = new java.util.BitSet();
    private boolean fixtureFaces;
    private boolean cullInnerLeaves;
    private boolean innerFoliageFaces;
    private boolean innerFoliageFace;
    private final boolean vegetationShading;
    private int lightColorIndex = -1;
    private double lightRed;
    private double lightGreen;
    private double lightBlue;
    private BlockGetter region;
    private BlockPos pos;
    private BlockState state;
    private int modelBucket;
    private int modelCutout;
    private boolean foliage;
    private boolean vegetation;
    private boolean glass;
    boolean exportGlassFaces;
    private boolean glassFace;
    private FluidState fluid;
    private final WaterCapture water = new WaterCapture();
    @SuppressWarnings("unchecked")
    private final ArrayList<WaterCapture.Run>[] waterRuns = new ArrayList[McLayers.COUNT];

    WaterCapture water() {
        return water;
    }

    List<WaterCapture.Run> waterRuns(ChunkSectionLayer layer) {
        var layerRuns = waterRuns[McLayers.index(layer)];
        return layerRuns == null ? List.of() : layerRuns;
    }
    private TerrainModelFaces modelFaces;
    private BlockStateModelSet bakedModels;
    private ConnectedGlass connectedGlass;

    private SectionCapture(Map<Identifier, TerrainEmission.Color> emissionColors, boolean vegetationShading) {
        this.emissionColors = emissionColors;
        this.vegetationShading = vegetationShading;
    }

    static SectionCapture begin(Map<Identifier, TerrainEmission.Color> emissionColors) {
        return begin(emissionColors, false);
    }

    static SectionCapture begin(Map<Identifier, TerrainEmission.Color> emissionColors, boolean vegetationShading) {
        SectionCapture capture = new SectionCapture(emissionColors, vegetationShading);
        ACTIVE.set(capture);
        return capture;
    }

    static SectionCapture begin(Map<Identifier, TerrainEmission.Color> colors, boolean vegetation, boolean materialLights) {
        return begin(colors, vegetation, materialLights, materialLights);
    }

    static SectionCapture begin(Map<Identifier, TerrainEmission.Color> colors, boolean vegetation, boolean materialLights, boolean textureEmission) {
        return begin(colors, vegetation, materialLights, textureEmission, textureEmission);
    }

    static SectionCapture begin(Map<Identifier, TerrainEmission.Color> colors, boolean vegetation, boolean materialLights,
                                boolean textureEmission, boolean mineralGlow) {
        return begin(colors, vegetation, materialLights, textureEmission, mineralGlow, materialLights);
    }

    static SectionCapture begin(Map<Identifier, TerrainEmission.Color> colors, boolean vegetation, boolean materialLights,
                                boolean textureEmission, boolean mineralGlow, boolean fixtureFaces) {
        return begin(colors, vegetation, materialLights, textureEmission, mineralGlow, fixtureFaces, false, false);
    }

    static SectionCapture begin(Map<Identifier, TerrainEmission.Color> colors, boolean vegetation, boolean materialLights,
                                boolean textureEmission, boolean mineralGlow, boolean fixtureFaces,
                                boolean cullInnerLeaves, boolean innerFoliageFaces) {
        var capture = begin(colors, vegetation);
        capture.fixtureFaces = fixtureFaces;
        capture.cullInnerLeaves = cullInnerLeaves;
        capture.innerFoliageFaces = cullInnerLeaves && innerFoliageFaces;
        capture.materialLights = materialLights;
        capture.textureEmission = textureEmission;
        capture.mineralGlow = textureEmission && mineralGlow;
        return capture;
    }

    static void end() {
        ACTIVE.remove();
    }

    public static SectionCapture active() {
        return ACTIVE.get();
    }

    public void useBakedModels(BlockStateModelSet models) {
        modelFaces = new TerrainModelFaces(models);
        bakedModels = models;
        connectedGlass = null;
    }

    void setInnerFoliageFace(boolean inner) {
        innerFoliageFace = inner;
    }

    // Legacy renderers expose baked quads during emission instead of passing the chosen parts.
    private ArrayList<BlockStateModelPart> currentParts;
    private net.minecraft.util.RandomSource modelRandom;

    List<BlockStateModelPart> modelParts() {
        if (currentParts == null) {
            currentParts = new ArrayList<>(1);
            modelRandom = net.minecraft.util.RandomSource.create();
        }
        if (currentParts.isEmpty()) McQuads.collect(bakedModels, state, modelRandom, state.getSeed(pos), currentParts);
        return currentParts;
    }

    BlockState blockState() { return state; }

    public void putModelQuad(List<BlockStateModelPart> parts, BlockQuadOutput output,
                             float x, float y, float z, BakedQuad quad, QuadInstance instance) {
        innerFoliageFace = false;
        glassFace = exportGlassFaces && glass && ConnectedGlass.glassSurface(state, quad);
        if (glass && bakedModels != null) {
            if (connectedGlass == null) {
                connectedGlass = new ConnectedGlass(bakedModels);
            }
            quad = connectedGlass.connect(region, pos, state, quad, BridgeSettings.connectedGlassEnabled());
            if (quad == null) {
                return;
            }
        }
        if (litCandleCake) {
            fixtureBody = isCakeCandleFace(quad);
        } else if (fixtureBody == null) {
            // A resource pack may light a normally unlit candle. Classify its casing before its first quad is written.
            fixtureBody = parts.stream().anyMatch(this::hasPackEmitter);
        }
        sampleLightColor(parts, quad, instance, x, y, z);
        if ((foliage || McLayers.cutout(McQuads.layer(quad, state))) && modelFaces != null) {
            modelFaces.put(parts, output, x, y, z, quad, instance, region, pos, state, foliage, cullInnerLeaves, this);
        } else {
            output.put(x, y, z, quad, instance);
        }
    }

    public void beginBlock(BlockGetter region, BlockPos pos, BlockState state) {
        finishLightColor();
        this.region = region;
        water.useRegion(region);
        this.pos = pos;
        this.state = state;
        if (currentParts != null) currentParts.clear();
        materialEmitterFace = false;
        innerFoliageFace = false;
        emissionMode = TextureEmission.PACKED;
        surfaceLevel = 0;
        modelHasEmitter = null;
        modelBucket = UNCLASSIFIED;
        modelCutout = UNCLASSIFIED;
        foliage = isFoliage(state);
        vegetation = !foliage && isVegetation(state);
        glass = ConnectedGlass.appliesTo(state);
        glassFace = false;
        int emission = state.getLightEmission();
        Block block = state.getBlock();
        sculkClusterEmitter = emission == 0 && (block == Blocks.SCULK || block == Blocks.SCULK_VEIN);
        if (textureEmission && sculkClusterEmitter) collectSculkFaces(region, pos);
        litCandleCake = materialLights && block instanceof CandleCakeBlock && state.getValue(CandleCakeBlock.LIT);
        cakeSurfacePatches = null;
        smallEmitter = materialLights && (litCandleCake || McBlocks.torch(block) || block instanceof LanternBlock
                || block instanceof CandleBlock || block instanceof EndRodBlock || block instanceof SeaPickleBlock
                || block instanceof AmethystClusterBlock);
        fixtureBody = !smallEmitter ? Boolean.FALSE : emission > 0 ? Boolean.TRUE : null;
        if (emission > 0) {
            int flags = lightFaces(region, pos, state);
            if (flags == FACE_SOURCE) {
                return;
            }
            addLight(emission, flags);
            if (smallEmitter || !emissionColors.isEmpty()) {
                lightColorIndex = lights.size() - 1;
            }
        }
    }

    private void addLight(int level, int flags) {
        if (lavaFaces && isLava(state) && !profiles.captured(state.getFluidState())) lavaLights.set(lights.size() / 2);
        addLight(localBlock(pos), level, flags, lightColor(state));
    }

    private static int localBlock(BlockPos pos) {
        return (pos.getX() & 15) | ((pos.getY() & 15) << 4) | ((pos.getZ() & 15) << 8);
    }

    private void addLight(int local, int level, int flags, int color) {
        lights.add((local << 12) | (flags << 4) | level);
        lights.add(color);
    }

    private void collectSculkFaces(BlockGetter region, BlockPos pos) {
        if (sculkNeighbor == null) sculkNeighbor = new BlockPos.MutableBlockPos();
        int local = localBlock(pos);
        // The high bit of each local coordinate selects an 8x8x8 cell.
        int cell = (local >> 3 & 1) | (local >> 6 & 2) | (local >> 9 & 4);
        for (Direction face : FACES) {
            BlockState neighbor = region.getBlockState(sculkNeighbor.setWithOffset(pos, face));
            if (!neighbor.isAir() && !transparentBlock(neighbor)) continue;
            if (sculkClusters == null) sculkClusters = new SculkCluster[8];
            var cluster = sculkClusters[cell];
            if (cluster == null) sculkClusters[cell] = cluster = new SculkCluster();
            cluster.add(local, face);
        }
    }

    private static final class SculkCluster {
        private final IntArrayList faces = new IntArrayList();
        private int sumX, sumY, sumZ;

        void add(int local, Direction face) {
            faces.add(local << 3 | face.get3DDataValue());
            // Work in half-block units so the face centers and their sum are exact.
            sumX += 2 * (local & 15) + 1 + face.getStepX();
            sumY += 2 * (local >> 4 & 15) + 1 + face.getStepY();
            sumZ += 2 * (local >> 8) + 1 + face.getStepZ();
        }

        void appendLight(SectionCapture capture) {
            int area = faces.size();
            long bestDistance = Long.MAX_VALUE;
            int anchor = Integer.MAX_VALUE;
            for (int i = 0; i < area; i++) {
                int candidate = faces.getInt(i);
                int local = candidate >> 3;
                Direction face = FACES[candidate & 7];
                // Compare distances to the centroid without dividing or rounding.
                long dx = (2 * (local & 15) + 1 + face.getStepX()) * area - sumX;
                long dy = (2 * (local >> 4 & 15) + 1 + face.getStepY()) * area - sumY;
                long dz = (2 * (local >> 8) + 1 + face.getStepZ()) * area - sumZ;
                long distance = dx * dx + dy * dy + dz * dz;
                if (distance < bestDistance || distance == bestDistance && candidate < anchor) {
                    bestDistance = distance;
                    anchor = candidate;
                }
            }
            int level = area >= 48 ? 6 : area >= 24 ? 5 : area >= 8 ? 4 : 3;
            capture.addLight(anchor >> 3, level, FACE_SOURCE | (1 << (anchor & 7)), SCULK_LIGHT_RGB);
        }
    }

    private static boolean isCakeCandleFace(BakedQuad quad) {
        String sprite = McQuads.material(quad).sprite().contents().name().getPath();
        if (sprite.equals("block/candle_lit") || sprite.endsWith("_candle_lit")) return true;
        if (sprite.startsWith("block/cake_")) return false;
        // For renamed sprites only infer the candle inside its vanilla 2x2-pixel footprint.
        // At the shared plane the upward face is frosting and the downward face is wax.
        boolean above = false;
        for (int i = 0; i < McQuads.CORNERS; i++) {
            var point = McQuads.position(quad, i);
            if (Math.abs(point.x() - 0.5f) > 1f / 16 || Math.abs(point.z() - 0.5f) > 1f / 16) return false;
            float y = point.y();
            if (y < 0.5f) return false;
            above |= y > 0.5f;
        }
        return above || McQuads.direction(quad) == Direction.DOWN;
    }

    private boolean hasPackEmitter(BlockStateModelPart part) {
        if (packEmits(part.getQuads(null))) return true;
        for (var face : FACES) if (packEmits(part.getQuads(face))) return true;
        return false;
    }

    private boolean packEmits(List<BakedQuad> quads) {
        for (var quad : quads) {
            var material = McQuads.material(quad);
            var color = emissionColors.get(material.sprite().contents().name());
            if (color != null && (color.authored() || textureEmission && material.lightEmission() > 0)
                    && color.tile() != null && !color.tile().patches(quad).isEmpty()) return true;
        }
        return false;
    }

    private boolean hasPreferredFace(BlockStateModelPart part) {
        if (preferred(part.getQuads(null))) return true;
        for (var face : FACES) if (preferred(part.getQuads(face))) return true;
        return false;
    }

    private boolean preferred(List<BakedQuad> quads) {
        for (var quad : quads) {
            var m = McQuads.material(quad);
            var c = emissionColors.get(m.sprite().contents().name());
            if (m.lightEmission() > 0 || c != null && !c.generic()) return true;
        }
        return false;
    }

    private void sampleLightColor(List<BlockStateModelPart> parts, BakedQuad quad, QuadInstance instance,
                                  float modelX, float modelY, float modelZ) {
        materialEmitterFace = false;
        emissionMode = TextureEmission.PACKED;
        surfaceLevel = 0;
        if (state == null || !sculkClusterEmitter && lightColorIndex < 0 && (!materialLights || state.getLightEmission() != 0)) {
            return;
        }
        var material = McQuads.material(quad);
        var color = emissionColors.get(material.sprite().contents().name());
        if (color == null) {
            return;
        }
        if (sculkClusterEmitter) {
            // Authored LabPBR also stays on the clustered local-light path.
            if (textureEmission && !color.generic()) emissionMode = color.mode();
            return;
        }
        boolean elementLight = textureEmission && material.lightEmission() > 0;
        boolean cakeSurface = litCandleCake && !fixtureBody;
        if (cakeSurface && !color.authored() && !elementLight) {
            materialEmitterFace = true;
            if (textureEmission) emissionMode = TextureEmission.DARK;
            return;
        }
        if (!color.authored() && state.getLightEmission() == 0 && !elementLight) {
            if (mineralGlow && color.ore()) emissionMode = TextureEmission.ORE_DIM;
            else if (textureEmission && color.sculkGlow()) emissionMode = color.mode();
            else if (textureEmission && !color.generic()) emissionMode = TextureEmission.DARK;
            return;
        }
        if (color.generic()) {
            if (!textureEmission) return;
            if (!elementLight) {
                if (modelHasEmitter == null) {
                    modelHasEmitter = parts.stream().anyMatch(p -> emittingParts.computeIfAbsent(p, this::hasPreferredFace));
                }
                if (modelHasEmitter) {
                    materialEmitterFace = true;
                    emissionMode = TextureEmission.DARK;
                    return;
                }
            }
        }
        if (textureEmission) {
            emissionMode = color.mode();
            if (!color.authored()) surfaceLevel = Math.max(state.getLightEmission(), material.lightEmission());
        }
        if (lightColorIndex < 0) {
            // Resource-pack-only emission is visual; the authoritative MC light engine stays untouched.
            if (color.tile() == null || color.tile().patches(quad).isEmpty()) return;
            int flags = lightFaces(region, pos, state);
            if (flags != 0 && (flags & (1 << McQuads.direction(quad).get3DDataValue())) == 0) return;
            addLight(elementLight ? material.lightEmission() : 15, flags);
            lightColorIndex = lights.size() - 1;
        }
        // Half the cross product of the diagonals gives the area of the baked face.
        var a = McQuads.position(quad, 0);
        var b = McQuads.position(quad, 1);
        var c = McQuads.position(quad, 2);
        var d = McQuads.position(quad, 3);
        double ax = c.x() - a.x(), ay = c.y() - a.y(), az = c.z() - a.z();
        double bx = d.x() - b.x(), by = d.y() - b.y(), bz = d.z() - b.z();
        double x = ay * bz - az * by, y = az * bx - ax * bz, z = ax * by - ay * bx;
        double area = 0.5 * Math.sqrt(x * x + y * y + z * z);
        double red = 1.0, green = 1.0, blue = 1.0;
        if (material.isTinted()) {
            red = green = blue = 0.0;
            for (int i = 0; i < McQuads.CORNERS; i++) {
                int tint = McBlockShading.color(instance, i);
                red += TerrainEmission.linear((tint >>> 16) & 255);
                green += TerrainEmission.linear((tint >>> 8) & 255);
                blue += TerrainEmission.linear(tint & 255);
            }
            red /= McQuads.CORNERS;
            green /= McQuads.CORNERS;
            blue /= McQuads.CORNERS;
        }
        if (materialLights && color.tile() != null) {
            materialEmitterFace = true;
            int info = lights.getInt(lightColorIndex - 1);
            List<SurfaceEmission.Patch> patches;
            if (cakeSurface) {
                if (cakeSurfacePatches == null) cakeSurfacePatches = new ArrayList<>();
                patches = cakeSurfacePatches;
            } else {
                patches = surfaceLights.computeIfAbsent(lightColorIndex - 1, unused -> new ArrayList<>());
            }
            int flags = (info >>> 4) & 255;
            if (flags == 0 || (flags & (1 << McQuads.direction(quad).get3DDataValue())) != 0) {
                double dx = modelX - (pos.getX() & 15);
                double dy = modelY - (pos.getY() & 15);
                double dz = modelZ - (pos.getZ() & 15);
                for (var patch : color.tile().patches(quad)) {
                    var placed = patch.placed(dx, dy, dz, red, green, blue);
                    if (placed.power() > 0 || textureEmission && placed.sample() != null && placed.sample().tint().lengthSqr() > 0) {
                        patches.add(placed);
                    }
                }
            }
        }
        lightRed += color.red() * red * area;
        lightGreen += color.green() * green * area;
        lightBlue += color.blue() * blue * area;
    }

    private void finishLightColor() {
        if (lightColorIndex >= 0) {
            var patches = surfaceLights.get(lightColorIndex - 1);
            int color = TerrainEmission.toRgb(lightRed, lightGreen, lightBlue, lights.getInt(lightColorIndex));
            if (smallEmitter) {
                boolean lantern = state.getBlock() instanceof LanternBlock;
                Vec3 center = lantern ? new Vec3(0.5, state.getValue(LanternBlock.HANGING) ? 0.28 : 0.22, 0.5) : null;
                double radius = lantern ? 0.09 : 0.035;
                if (patches == null) {
                    // The atlas may not have a material record for a native MC light yet.
                    if (litCandleCake) center = new Vec3(0.5, 14.5 / 16, 0.5);
                    if (center == null) center = state.getShape(region, pos).bounds().getCenter();
                    int wickColor = litCandleCake && cakeSurfacePatches != null ? lights.getInt(lightColorIndex) : color;
                    Vec3 rgb = new Vec3(TerrainEmission.linear(wickColor >> 16 & 255),
                            TerrainEmission.linear(wickColor >> 8 & 255), TerrainEmission.linear(wickColor & 255));
                    patches = new ArrayList<>();
                    patches.add(new SurfaceEmission.Patch(center, new Vec3(0,1,0), new Vec3(1,0,0), 0, radius, rgb));
                    surfaceLights.put(lightColorIndex - 1, patches);
                } else {
                    SurfaceEmission.compactSmallEmitter(patches, center, radius);
                }
                if (cakeSurfacePatches != null) patches.addAll(cakeSurfacePatches);
            }
            lights.set(lightColorIndex, color);
            lightColorIndex = -1;
            lightRed = lightGreen = lightBlue = 0.0;
        }
    }

    static boolean isFoliage(BlockState state) {
        return state.getBlock() instanceof LeavesBlock || state.is(BlockTags.LEAVES);
    }

    static boolean isVegetation(BlockState state) {
        Block block = state.getBlock();
        return block instanceof VegetationBlock
                || block instanceof SugarCaneBlock
                || block instanceof VineBlock
                || block instanceof GrowingPlantBlock
                || block instanceof HangingRootsBlock
                || block instanceof BambooSaplingBlock
                || block instanceof SporeBlossomBlock
                || state.is(BlockTags.FLOWERS)
                || state.is(BlockTags.CROPS);
    }

    private static boolean transparentBlock(BlockState state) {
        Block block = state.getBlock();
        return McBlocks.transparent(block) || block instanceof HalfTransparentBlock || state.is(Blocks.BEACON);
    }

    private static boolean closesFace(BlockGetter level, BlockPos pos, BlockState state, Direction face) {
        return state.getRenderShape() == RenderShape.MODEL && !transparentBlock(state)
                && (McTerrain.solid(state, level, pos) || Block.isShapeFullBlock(McTerrain.face(state, level, pos, face))
                    || state.isCollisionShapeFullBlock(level, pos));
    }

    static int lightFaces(BlockGetter level, BlockPos pos, BlockState state) {
        boolean lava = isLava(state);
        if (!lava && state.getRenderShape() != RenderShape.MODEL) return 0;
        boolean surface = lava || (!transparentBlock(state)
                && (McTerrain.solid(state, level, pos) || state.isCollisionShapeFullBlock(level, pos)));
        Direction front = state.getBlock() instanceof AbstractFurnaceBlock
                ? state.getValue(AbstractFurnaceBlock.FACING) : null;
        int flags = FACE_SOURCE;
        BlockPos.MutableBlockPos adjacent = new BlockPos.MutableBlockPos();
        for (Direction face : FACES) {
            if (front != null && face != front) {
                continue;
            }
            adjacent.setWithOffset(pos, face);
            BlockState neighbor = level.getBlockState(adjacent);
            if (!surface) {
                // A point fixture needs just one opening. Collision alone cannot seal
                // a face because a grille or a transparent block may still pass light.
                if (!McTerrain.solid(neighbor, level, adjacent) || transparentBlock(neighbor)) return 0;
                continue;
            }
            if (!(lava && isLava(neighbor))
                    && !closesFace(level, adjacent, neighbor, face.getOpposite())) {
                flags |= 1 << face.get3DDataValue();
            }
        }
        int exposed = flags & FACE_MASK;
        if (Integer.bitCount(exposed) == 1) {
            int face = Integer.numberOfTrailingZeros(exposed);
            adjacent.setWithOffset(pos, FACES[face]);
            BlockState cover = level.getBlockState(adjacent);
            if (cover.getRenderShape() == RenderShape.MODEL && !transparentBlock(cover)
                    && Shapes.joinIsNotEmpty(cover.getCollisionShape(level, adjacent),
                    LIGHT_COVER_VOLUMES[face], BooleanOp.AND)) {
                flags |= COVERED_FACE;
            }
        }
        return flags;
    }

    private static boolean isLava(BlockState state) {
        FluidState fluid = state.getFluidState();
        return McBlockShading.lava(fluid) || fluid.is(FluidTags.LAVA);
    }

    public void setFluid(FluidState fluid) {
        this.fluid = fluid;
        emissionMode = TextureEmission.PACKED;
        materialEmitterFace = false;
        innerFoliageFace = false;
        surfaceLevel = 0;
        if (textureEmission && fluid != null && McBlockShading.lava(fluid) && !profiles.captured(fluid)) {
            var lava = emissionColors.get(LAVA_STILL);
            if (lava != null) {
                emissionMode = lava.mode();
                if (!lava.authored()) surfaceLevel = state.getLightEmission();
            }
        }
    }

    public void selectLayer(ChunkSectionLayer layer, int firstVertex) {
        if (textureEmission) {
            boolean lava = fluid != null && McBlockShading.lava(fluid) && !profiles.captured(fluid);
            int owner = lava && lightColorIndex >= 0 ? lightColorIndex - 1 : -1;
            var spans = lavaRuns[McLayers.index(layer)];
            if (spans == null && owner >= 0) lavaRuns[McLayers.index(layer)] = spans = new ArrayList<>();
            LavaRun previous = spans == null || spans.isEmpty() ? null : spans.get(spans.size() - 1);
            if (spans != null && (previous == null || previous.source != owner)) {
                if (previous != null && previous.firstQuad == firstVertex / 4) spans.remove(spans.size() - 1);
                spans.add(new LavaRun(firstVertex/4, owner));
            }
        }
        int bucket = nativeBucket(layer);
        if (profiles != FluidProfiles.EMPTY) {
            var profile = fluid == null ? null : profiles.get(fluid.getType());
            if (profile != null && fluidRuns == null) fluidRuns = new FluidRuns(McLayers.COUNT);
            if (fluidRuns != null) fluidRuns.select(McLayers.index(layer), firstVertex / 4, profile, bucket);
        }
        if (fluid != null) {
            if (profiles.water(fluid)) {
                bucket = BridgeWire.WATER;
                var layerRuns = waterRuns[McLayers.index(layer)];
                if (layerRuns == null) {
                    layerRuns = new ArrayList<>();
                    waterRuns[McLayers.index(layer)] = layerRuns;
                }
                var run = new WaterCapture.Run(firstVertex / 4, water.cell(pos));
                int lastRun = layerRuns.size() - 1;
                if (lastRun >= 0 && layerRuns.get(lastRun).firstQuad() == run.firstQuad()) {
                    layerRuns.set(lastRun, run);
                } else {
                    layerRuns.add(run);
                }
            }
        } else if (state != null) {
            if (foliage) {
                bucket = BridgeWire.FOLIAGE;
            } else {
                if (modelBucket == UNCLASSIFIED) {
                    modelBucket = classifyModel(region, pos, state);
                }
                // A thin model stays in its semantic bucket even if its sprite has fractional alpha.
                if (modelBucket == BridgeWire.CUTOUT_NO_SHADOW ||
                        (modelBucket == BridgeWire.CUTOUT && !McLayers.translucent(layer))) {
                    bucket = modelBucket;
                } else if (McLayers.cutout(layer)) {
                    if (modelCutout == UNCLASSIFIED) {
                        modelCutout = state.getCollisionShape(region, pos).isEmpty()
                                ? BridgeWire.CUTOUT_NO_SHADOW : BridgeWire.CUTOUT;
                    }
                    bucket = modelCutout;
                }
            }
        }

        // Bit 7 identifies fixture bodies on Cutout, vegetation on CutoutNoShadow, and inner leaf planes on Foliage.
        boolean fixture = fluid == null && Boolean.TRUE.equals(fixtureBody);
        if (fixture) bucket = fixtureFaces ? BridgeWire.CUTOUT : BridgeWire.CUTOUT_NO_SHADOW;
        boolean innerFoliage = fluid == null && !fixture && innerFoliageFaces && innerFoliageFace && bucket == BridgeWire.FOLIAGE;
        boolean lavaSurface = lavaFaces && fluid != null && profiles.molten(fluid);
        if (lavaSurface) bucket = BridgeWire.SOLID;
        // Translucent bit 7 is negotiated separately. Older viewers reject it.
        boolean window = fluid == null && !fixture && glassFace;
        if (window) bucket = BridgeWire.TRANSLUCENT;
        int entry = (window || lavaSurface || fixture && fixtureFaces
                || vegetationShading && vegetation && bucket == BridgeWire.CUTOUT_NO_SHADOW
                || innerFoliage)
                ? (bucket | VEGETATION_BIT) : bucket;
        if (fluid == null && materialEmitterFace) entry |= MATERIAL_LIGHT_BIT;
        entry |= emissionMode << 3 | surfaceLevel << 8;
        IntArrayList changes = runs[McLayers.index(layer)];
        if (changes == null) {
            changes = new IntArrayList();
            changes.add(nativeBucket(layer));
            runs[McLayers.index(layer)] = changes;
        }
        int lastIndex = changes.size() - 1;
        int last = changes.getInt(lastIndex);
        if ((last & ENTRY_MASK) != entry) {
            int marker = (firstVertex << BUCKET_BITS) | entry;
            if ((last >>> BUCKET_BITS) == firstVertex) {
                changes.set(lastIndex, marker);
            } else {
                changes.add(marker);
            }
        }
    }

    int lavaCorner(BlockPos base, float x, float y, float z) {
        if (lavaFlow == null) lavaFlow = new LavaFlow(region, profiles);
        return lavaFlow.corner(base, x, y, z);
    }

    int lavaOwner(ChunkSectionLayer layer, int quad) {
        var runs = lavaRuns[McLayers.index(layer)];
        if (runs == null) return -1;
        int lo = 0, hi = runs.size();
        while (lo < hi) {
            int mid = (lo+hi) >>> 1;
            if (runs.get(mid).firstQuad <= quad) lo=mid+1; else hi=mid;
        }
        return lo == 0 ? -1 : runs.get(lo-1).source;
    }

    int addLavaFace(int owner, Vec3[] p, int[] uv, int face) {
        var color = emissionColors.get(LAVA_FLOW);
        double u=0, v=0;
        for (int coord : uv) { u += coord >>> 16; v += coord & 65535; }
        if (color == null || color.tile().bounds == null || !color.tile().bounds.contains(u/(4*65535),v/(4*65535)))
            color = emissionColors.get(LAVA_STILL);
        if (color == null) return TextureEmission.PACKED;
        int info = lights.getInt(owner);
        var list = surfaceLights.computeIfAbsent(owner, unused -> new ArrayList<>());
        int flags = (info >>> 4) & FACE_MASK;
        if (face < 6 && (flags & (1 << face)) == 0) return color.mode();
        Vec3 a=p[1].subtract(p[0]), d=p[2].subtract(p[0]), b=p[3].subtract(p[0]);
        Vec3 n1=a.cross(d), n2=d.cross(b), normal=n1.add(n2).normalize();
        double area=.5*(n1.length()+n2.length());
        if (area < 1.e-6 || normal.lengthSqr()<.9 || !color.tile().hasEmission()) return color.mode();
        Vec3 axis=a.subtract(normal.scale(a.dot(normal))).normalize();
        if (axis.lengthSqr()<.9) return color.mode();
        int local=info>>>12;
        Vec3 center=p[0].add(p[1]).add(p[2]).add(p[3]).scale(.25).subtract(local&15,(local>>>4)&15,(local>>>8)&15);
        double width=a.length();
        var sample=new SurfaceEmission.Sample(uv[0],uv[1],uv[2],uv[3],color.mode(),area,new Vec3(1,1,1));
        list.add(new SurfaceEmission.Patch(center,normal,axis,width,area/width,
                new Vec3(color.red(),color.green(),color.blue()).scale(area),sample));
        return color.mode();
    }

    byte[] bucketsFor(ChunkSectionLayer layer, int vertices, int[] counts) {
        return bucketsFor(layer,vertices,counts,null);
    }

    byte[] bucketsFor(ChunkSectionLayer layer, int vertices, int[] counts, byte[] levels) {
        byte[] buckets = new byte[vertices / 4];
        IntArrayList changes = runs[McLayers.index(layer)];
        if (changes == null) {
            int bucket = nativeBucket(layer);
            Arrays.fill(buckets, (byte) bucket);
            counts[bucket] += vertices;
            return buckets;
        }
        for (int i = 0; i < changes.size(); ++i) {
            int marker = changes.getInt(i);
            int start = marker >>> BUCKET_BITS;
            int end = i + 1 < changes.size() ? changes.getInt(i + 1) >>> BUCKET_BITS : vertices;
            if ((start & 3) != 0 || (end & 3) != 0 || end > vertices || start > end) {
                throw new IllegalArgumentException("Section compiler emitted a partial quad in " + layer);
            }
            int entry = marker & ENTRY_MASK;
            int bucket = entry & BUCKET_MASK;
            byte packed = (byte) entry;
            Arrays.fill(buckets, start / 4, end / 4, packed);
            if (levels != null) Arrays.fill(levels,start/4,end/4,(byte)(entry >>> 8));
            counts[bucket] += end - start;
        }
        return buckets;
    }

    // The worker already resolved resource-pack emission and per-fixture colors while
    // baking the mesh. Reuse them before encodeLights adds synthetic cluster proxies.
    void writeVoxelEmission(int[] cells) {
        finishLightColor();
        for (int i = 0; i < lights.size(); i += 2) {
            int info = lights.getInt(i);
            int local = info >>> 12;
            int xyz = (local & 15) | ((local >>> 4) & 240) | ((local & 240) << 4);
            cells[xyz] = ((info & 15) << 24) | (lights.getInt(i + 1) & 0xffffff);
        }
    }

    ByteBuffer encodeLights(int scene, SectionPos section, boolean supportsCoveredFaces) {
        return encodeLights(scene, section, supportsCoveredFaces, BridgeWire.MAX_MATERIAL_LIGHTS_BYTES);
    }

    ByteBuffer encodeLights(int scene, SectionPos section, boolean supportsCoveredFaces, int maxBytes) {
        finishLightColor();
        if (sculkClusters != null) {
            for (var cluster : sculkClusters) if (cluster != null) cluster.appendLight(this);
            sculkClusters = null;
        }
        int count = lights.size() / 2;
        int bytes = BridgeWire.SECTION_LIGHTS_HEADER_BYTES + count * BridgeWire.SECTION_LIGHT_BYTES;
        // Keep the v28 mapping size even when an exceptionally large mesh uses the reserved large lane.
        var included = new java.util.BitSet(count);
        var sampled = new HashMap<Integer, Integer>();
        for (int i = 0; i < lights.size(); i += 2) {
            var patches = surfaceLights.get(i);
            if (patches == null) continue;
            if (patches.size() > SurfaceEmission.MAX_PATCHES) {
                // A composite cake puts its single wick first. Rank the remaining surface patches for the wire limit.
                int firstSurface = patches.get(0).width() == 0 ? 1 : 0;
                patches.subList(firstSurface, patches.size()).sort(Comparator.comparingDouble(SurfaceEmission.Patch::power).reversed());
            }
            int extra = 1 + Math.min(patches.size(), SurfaceEmission.MAX_PATCHES) * SurfaceEmission.PATCH_BYTES;
            int bits = 0;
            if (textureEmission) {
                for (int j = 0; j < Math.min(patches.size(), SurfaceEmission.MAX_PATCHES); j++)
                    if (patches.get(j).sample() != null) bits |= 1 << j;
            }
            int liveBytes = bits == 0 ? 0 : Integer.BYTES + Integer.bitCount(bits) * SurfaceEmission.SAMPLE_BYTES;
            if (bits != 0 && extra + liveBytes <= maxBytes - bytes) {
                sampled.put(i,bits);
                extra += liveBytes;
            }
            if (extra <= maxBytes - bytes) {
                included.set(i / 2);
                bytes += extra;
            }
        }
        ByteBuffer frame = BridgeWire.frame(BridgeWire.SECTION_LIGHTS, bytes)
                .putInt(scene).putInt(section.x()).putInt(section.y()).putInt(section.z()).putShort((short) count);
        for (int i = 0; i < lights.size(); i += 2) {
            int locationAndLevel = lights.getInt(i);
            int color = lights.getInt(i + 1);
            frame.putShort((short) (locationAndLevel >>> 12));
            frame.put((byte) (color >>> 16)).put((byte) (color >>> 8)).put((byte) color);
            boolean spatial = included.get(i / 2);
            int bits = sampled.getOrDefault(i,0);
            frame.put((byte) ((locationAndLevel & 15) | (lavaLights.get(i / 2) ? 0x20 : 0) | (spatial ? 0x80 : 0) | (bits != 0 ? 0x40 : 0)));
            int flags = (locationAndLevel >>> 4) & 0xff;
            frame.put((byte) (supportsCoveredFaces ? flags : flags & ~COVERED_FACE));
            if (spatial) {
                var patches = surfaceLights.get(i);
                int n = Math.min(patches.size(), SurfaceEmission.MAX_PATCHES);
                frame.put((byte) n);
                if (bits != 0) frame.putInt(bits);
                for (int j = 0; j < n; ++j) {
                    var p = patches.get(j);
                    p.write(frame);
                    if ((bits & (1 << j)) != 0) p.sample().write(frame);
                }
            }
        }
        return frame.flip();
    }

    static ByteBuffer lightFrame(int scene, SectionPos section, int count) {
        return BridgeWire.frame(BridgeWire.SECTION_LIGHTS,
                        BridgeWire.SECTION_LIGHTS_HEADER_BYTES + count * BridgeWire.SECTION_LIGHT_BYTES)
                .putInt(scene).putInt(section.x()).putInt(section.y()).putInt(section.z()).putShort((short) count);
    }

    private static int classifyModel(BlockGetter region, BlockPos pos, BlockState state) {
        if (McTerrain.solid(state, region, pos)) {
            return NATIVE;
        }
        var block = state.getBlock();
        if (state.is(Blocks.LADDER) || block instanceof FenceBlock || block instanceof FenceGateBlock
                || block instanceof DoorBlock || block instanceof TrapDoorBlock
                || block instanceof TorchBlock || block instanceof LanternBlock) {
            return BridgeWire.CUTOUT;
        }
        if (state.is(Blocks.REDSTONE_WIRE) || state.is(Blocks.LILY_PAD)
                || block instanceof BaseRailBlock || state.is(BlockTags.RAILS) || state.is(BlockTags.FLOWERS)
                || (block instanceof VegetationBlock && state.getCollisionShape(region, pos).isEmpty())) {
            return BridgeWire.CUTOUT_NO_SHADOW;
        }
        return NATIVE;
    }

    private static int nativeBucket(ChunkSectionLayer layer) {
        if (McLayers.translucent(layer)) return BridgeWire.TRANSLUCENT;
        return McLayers.cutout(layer) ? BridgeWire.CUTOUT : BridgeWire.SOLID;
    }

    static int lightColor(BlockState state) {
        var id = BuiltInRegistries.BLOCK.getKey(state.getBlock());
        if (!id.getNamespace().equals("minecraft")) {
            return 0xFFF0DC;
        }
        return switch (id.getPath()) {
            case "soul_torch", "soul_wall_torch", "soul_lantern", "soul_campfire", "soul_fire" -> 0x63DFFF;
            case "end_portal", "end_gateway" -> 0x4EC5E8;
            case "sea_lantern", "end_rod", "beacon", "pearlescent_froglight", "ice_crystal" -> 0xD9F4FF;
            case "crying_obsidian", "respawn_anchor" -> 0x9315FF;
            case "nether_portal" -> 0xB424FF;
            case "shroomlight" -> 0xFF9A28;
            case "amethyst_cluster", "large_amethyst_bud", "medium_amethyst_bud", "small_amethyst_bud" -> 0xB58CFF;
            case "redstone_torch", "redstone_wall_torch", "redstone_ore", "deepslate_redstone_ore" -> 0xFF4433;
            case "lava", "magma_block", "fire", "campfire", "furnace", "blast_furnace", "smoker" -> 0xFF692D;
            case "copper_torch", "copper_wall_torch", "copper_lantern", "exposed_copper_lantern",
                 "weathered_copper_lantern", "oxidized_copper_lantern", "waxed_copper_lantern",
                 "waxed_exposed_copper_lantern", "waxed_weathered_copper_lantern", "waxed_oxidized_copper_lantern" -> 0x8DFFAC;
            default -> 0xFFC474;
        };
    }
}
