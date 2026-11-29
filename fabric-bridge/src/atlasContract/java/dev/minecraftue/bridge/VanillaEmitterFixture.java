package dev.minecraftue.bridge;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import com.mojang.blaze3d.platform.NativeImage;
import com.mojang.blaze3d.vertex.QuadInstance;
import net.minecraft.client.model.geom.builders.UVPair;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.SectionPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.resources.MultiPackResourceManager;
import net.minecraft.world.level.BlockGetter;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.CandleBlock;
import net.minecraft.world.level.block.LanternBlock;
import net.minecraft.world.level.block.state.properties.BlockStateProperties;
import org.joml.Vector3f;

import java.io.InputStreamReader;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Objects;

/** Stock texture samples and body-model UVs, sent through the production capture and shared-memory encoder. */
final class VanillaEmitterFixture {
    private static final String[] NAMES = {"magma", "lantern", "torch"};
    // Corners as xyz bit masks. Side faces run bottom-left, bottom-right, top-right, top-left.
    private static final int[][] CORNERS = {{0,4,5,1}, {2,3,7,6}, {4,0,2,6}, {1,5,7,3}, {0,1,3,2}, {5,4,6,7}};

    static void write(Path output, BlockGetter world) throws Exception {
        var textures = new ArrayList<TerrainAtlas.Sprite>();
        var renderSprites = new ArrayList<TextureAtlasSprite>();
        try (var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of())) {
            int x = 16; // Slot zero is the neutral floor in validate_material_lights.py.
            for (String name : List.of("magma", "lantern", "torch", "candle_lit", "end_rod")) {
                renderSprites.add(stockSprite(name, x, textures));
                x += 16;
            }
            try (var atlas = TerrainAtlasCache.prepare(null, new TerrainAtlasCache.Layout(128, 16, 1),
                    textures, resources, TerrainReliefSettings.DISABLED)) {
                var capture = SectionCapture.begin(atlas.emissionColors, false, true);
                try {
                    var states = List.of(Blocks.MAGMA_BLOCK.defaultBlockState(), Blocks.LANTERN.defaultBlockState(),
                            Blocks.TORCH.defaultBlockState());
                    for (int i = 0; i < NAMES.length; i++) {
                        capture.beginBlock(world, new BlockPos(7+i, 1, 8), states.get(i));
                        JsonObject body = null;
                        if (i > 0) {
                            String file = "/assets/minecraft/models/block/template_" + NAMES[i] + ".json";
                            try (var reader = new InputStreamReader(Objects.requireNonNull(
                                    VanillaEmitterFixture.class.getResourceAsStream(file)), StandardCharsets.UTF_8)) {
                                body = JsonParser.parseReader(reader).getAsJsonObject().getAsJsonArray("elements").get(0).getAsJsonObject();
                            }
                        }
                        for (Direction face : Direction.values()) {
                            BakedQuad quad = face(renderSprites.get(i), body, face);
                            var patches = atlas.emissionColors.get(textures.get(i).name()).tile().patches(quad);
                            if (i == 1 && face.getAxis() == Direction.Axis.Y && !patches.isEmpty())
                                throw new AssertionError("lantern metal base and lid emitted light");
                            if (i == 2 && patches.stream().anyMatch(p -> p.center().y < 0.5))
                                throw new AssertionError("torch proxy on its shaft");
                            capture.putModelQuad(List.of(), (x0,y,z,q,instance) -> {}, 7+i, 1, 8, quad, new QuadInstance());
                        }
                    }
                    var wire = capture.encodeLights(1, SectionPos.of(0, 0, 0), true);
                    verifyCompactEmitters(wire.asReadOnlyBuffer());
                    var bytes = new byte[wire.remaining()];
                    wire.get(bytes);
                    Files.write(output.resolve("vanilla-lights.bin"), bytes);
                    checkSmallFixtures(world, atlas, renderSprites.get(1));
                    verifyStockWicks(world, atlas, renderSprites, output);
                } finally { SectionCapture.end(); }
            }
        } finally { renderSprites.forEach(TextureAtlasSprite::close); }
        CandleCakeFixture.verify(output.resolve("candle-cakes"), world);
    }

    static TextureAtlasSprite stockSprite(String name, int x, List<TerrainAtlas.Sprite> textures) throws Exception {
        NativeImage image;
        try (var input = VanillaEmitterFixture.class.getResourceAsStream("/assets/minecraft/textures/block/" + name + ".png")) {
            image = NativeImage.read(Objects.requireNonNull(input));
        }
        var id = Identifier.withDefaultNamespace("block/" + name);
        int[] frames = java.util.stream.IntStream.range(0, image.getHeight() / 16).toArray();
        textures.add(new TerrainAtlas.Sprite(id, new NativeImage[]{image}, x, 0, 16, 16, 0, 0, 0, frames));
        var contents = new SpriteContents(id, new FrameSize(16, 16), image);
        return new TextureAtlasSprite(TextureAtlas.LOCATION_BLOCKS, contents, 128, 16, x, 0, 0) {};
    }

    private static void verifyStockWicks(BlockGetter world, TerrainAtlasCache.Entry atlas,
                                         List<TextureAtlasSprite> sprites, Path output) throws Exception {
        var lit = Blocks.CANDLE.defaultBlockState().setValue(BlockStateProperties.LIT, true);
        var states = List.of(lit, lit.setValue(CandleBlock.CANDLES, 4), Blocks.END_ROD.defaultBlockState());
        var models = List.of("template_candle", "template_four_candles", "end_rod");
        var rows = new ArrayList<>(List.of("model,rawPatches,previousMaxProxies,newPointLights"));
        for (int i = 0; i < models.size(); i++) {
            var sprite = sprites.get(i == 2 ? 4 : 3);
            var tile = atlas.emissionColors.get(sprite.contents().name()).tile();
            var capture = SectionCapture.begin(atlas.emissionColors, false, true);
            capture.beginBlock(world, new BlockPos(8,5,8), states.get(i));
            int raw = 0;
            String path = "/assets/minecraft/models/block/" + models.get(i) + ".json";
            try (var reader = new InputStreamReader(Objects.requireNonNull(
                    VanillaEmitterFixture.class.getResourceAsStream(path)), StandardCharsets.UTF_8)) {
                for (var entry : JsonParser.parseReader(reader).getAsJsonObject().getAsJsonArray("elements")) {
                    var element = entry.getAsJsonObject();
                    for (var side : Direction.values()) {
                        if (!element.getAsJsonObject("faces").has(side.getSerializedName())) continue;
                        var quad = face(sprite, element, side);
                        raw += tile.patches(quad).size();
                        capture.putModelQuad(List.of(), (x,y,z,q,instance) -> {}, 8,5,8,quad,new QuadInstance());
                    }
                }
            }
            var wire = capture.encodeLights(1, SectionPos.of(0,0,0), true);
            if (raw <= 1 || wire.get(30) != 1 || wire.getShort(31+12) != 0)
                throw new AssertionError("stock wick reduction failed for " + models.get(i));
            rows.add(models.get(i) + "," + raw + "," + Math.min(raw, SurfaceEmission.MAX_PATCHES) + ",1");
        }
        Files.write(output.resolve("stock-wicks.csv"), rows);
    }

    private static void checkSmallFixtures(BlockGetter world, TerrainAtlasCache.Entry atlas,
                                           TextureAtlasSprite sprite) {
        var p = new BlockPos(8, 5, 8);
        var hanging = LanternBlock.HANGING;
        var copperLantern = BuiltInRegistries.BLOCK.getValue(Identifier.withDefaultNamespace("copper_lantern"));
        var states = List.of(Blocks.LANTERN.defaultBlockState(), Blocks.LANTERN.defaultBlockState().setValue(hanging, true),
                Blocks.SOUL_LANTERN.defaultBlockState().setValue(hanging, true), copperLantern.defaultBlockState(),
                Blocks.SOUL_TORCH.defaultBlockState(), Blocks.WALL_TORCH.defaultBlockState(), Blocks.REDSTONE_TORCH.defaultBlockState(),
                Blocks.CANDLE.defaultBlockState().setValue(BlockStateProperties.LIT, true),
                Blocks.CANDLE.defaultBlockState().setValue(BlockStateProperties.LIT, true).setValue(CandleBlock.CANDLES, 4),
                Blocks.END_ROD.defaultBlockState(), Blocks.SEA_PICKLE.defaultBlockState(), Blocks.AMETHYST_CLUSTER.defaultBlockState());
        for (var state : states) {
            var capture = SectionCapture.begin(atlas.emissionColors, false, true);
            capture.beginBlock(world, p, state);
            // A deliberately multi-face emissive resource pack, independent of the vanilla sprite layout.
            for (var side : Direction.values()) {
                capture.putModelQuad(List.of(), (x,y,z,q,instance) -> {}, 8, 5, 8, face(sprite, null, side), new QuadInstance());
            }
            capture.selectLayer(ChunkSectionLayer.SOLID, 0);
            byte bucket = capture.bucketsFor(ChunkSectionLayer.SOLID, 4, new int[BridgeWire.TERRAIN_BUCKETS])[0];
            if ((bucket & (BridgeWire.FACE_VEGETATION | SectionCapture.BUCKET_MASK)) != (BridgeWire.FACE_VEGETATION | BridgeWire.CUTOUT))
                throw new AssertionError("missing fixture mesh flag " + state);
            var wire = capture.encodeLights(1, SectionPos.of(0,0,0), true);
            if (wire.getShort(21) != 1 || wire.get(30) != 1 || (wire.get(28) & 15) != state.getLightEmission())
                throw new AssertionError("fixture not encoded as one light at vanilla level " + state);
            int start = (wire.get(28) & 64) == 0 ? 31 : 35;
            if (wire.getShort(start + 12) != 0) throw new AssertionError("fixture unexpectedly encoded as area light " + state);
            if (state.getBlock() instanceof LanternBlock) {
                double height = state.getValue(hanging) ? 0.28 : 0.22;
                if (wire.getShort(start) != 512 || wire.getShort(start+4) != 512 ||
                        wire.getShort(start+2) != Math.round(1024*height) || wire.getShort(start+14) != 92)
                    throw new AssertionError("invalid lantern wick " + state);
            }
        }
        for (var block : List.of(Blocks.IRON_BARS, Blocks.OAK_TRAPDOOR, Blocks.STONE, Blocks.SEA_LANTERN,
                Blocks.GLOWSTONE, Blocks.SHROOMLIGHT, Blocks.PEARLESCENT_FROGLIGHT, Blocks.CANDLE)) {
            var capture = SectionCapture.begin(atlas.emissionColors, false, true);
            capture.beginBlock(world, p, block.defaultBlockState());
            capture.selectLayer(ChunkSectionLayer.CUTOUT, 0);
            if ((capture.bucketsFor(ChunkSectionLayer.CUTOUT, 4, new int[BridgeWire.TERRAIN_BUCKETS])[0] & 0x80) != 0)
                throw new AssertionError("non-fixture marked " + block);
        }
    }

    private static void verifyCompactEmitters(ByteBuffer wire) {
        wire.position(21);
        if (wire.getShort() != 3) throw new AssertionError("missing stock emitter");
        for (int i = 0; i < NAMES.length; i++) {
            wire.position(wire.position() + 5);
            int level = Byte.toUnsignedInt(wire.get());
            wire.get();
            if ((level & 0x80) == 0) throw new AssertionError("missing stock emitter geometry");
            int count = Byte.toUnsignedInt(wire.get());
            int samples = (level & 0x40) == 0 ? 0 : wire.getInt();
            if (i > 0 && count != 1) throw new AssertionError(NAMES[i] + " needs one point light");
            for (int j = 0; j < count; j++) {
                int start = wire.position();
                if (i > 0) {
                    double x = wire.getShort(start) / 1024.0;
                    double y = wire.getShort(start + 2) / 1024.0;
                    double z = wire.getShort(start + 4) / 1024.0;
                    double radius = wire.getShort(start + 14) / 1024.0;
                    boolean centered = Math.abs(x - 0.5) < 0.001 && Math.abs(z - 0.5) < 0.001;
                    boolean validHeight = i == 1 ? Math.abs(y - 0.22) < 0.001 : y >= 0.5;
                    if (wire.getShort(start + 12) != 0 || !centered || !validHeight
                            || Math.abs(radius - (i == 1 ? 0.09 : 0.035)) > 0.001) {
                        throw new AssertionError(NAMES[i] + " invalid wick " + x + "," + y + "," + z + " r=" + radius);
                    }
                }
                wire.position(start + SurfaceEmission.PATCH_BYTES
                        + ((samples & (1 << j)) == 0 ? 0 : SurfaceEmission.SAMPLE_BYTES));
            }
        }
    }

    static BakedQuad face(TextureAtlasSprite sprite, JsonObject body, Direction direction) {
        JsonArray uv = body == null ? null : body.getAsJsonObject("faces").getAsJsonObject(direction.getSerializedName()).getAsJsonArray("uv");
        Vector3f[] p = new Vector3f[4];
        long[] tex = new long[4];
        for (int i = 0; i < 4; i++) {
            int corner = CORNERS[direction.get3DDataValue()][i];
            p[i] = new Vector3f();
            for (int axis = 0; axis < 3; axis++) {
                boolean high = (corner & (4 >> axis)) != 0;
                float value = body == null ? (high ? 1 : 0) : body.getAsJsonArray(high ? "to" : "from").get(axis).getAsFloat() / 16;
                p[i].setComponent(axis, value);
            }
            if (body != null && body.has("rotation")) {
                var rot = body.getAsJsonObject("rotation");
                var origin = rot.getAsJsonArray("origin");
                if (!rot.get("axis").getAsString().equals("y")) throw new AssertionError("unsupported fixture rotation");
                var pivot = new Vector3f(origin.get(0).getAsFloat(), origin.get(1).getAsFloat(), origin.get(2).getAsFloat()).div(16);
                p[i].sub(pivot).rotateY((float) Math.toRadians(rot.get("angle").getAsDouble())).add(pivot);
            }
            boolean right = i == 1 || i == 2, bottom = i < 2;
            float u = uv == null ? (right ? 1 : 0) : uv.get(right ? 2 : 0).getAsFloat()/16;
            float v = uv == null ? (bottom ? 1 : 0) : uv.get(bottom ? 3 : 1).getAsFloat()/16;
            tex[i] = UVPair.pack(sprite.getU(u), sprite.getV(v));
        }
        return new BakedQuad(p[0],p[1],p[2],p[3],tex[0],tex[1],tex[2],tex[3],direction,
                new BakedQuad.MaterialInfo(sprite, ChunkSectionLayer.SOLID, null, -1, true, 0));
    }
}
