package dev.minecraftue.bridge;

import com.google.gson.JsonArray;
import com.google.gson.JsonParser;
import com.mojang.blaze3d.vertex.QuadInstance;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.SectionPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.resources.MultiPackResourceManager;
import net.minecraft.world.level.BlockGetter;
import net.minecraft.world.level.block.CandleCakeBlock;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.phys.Vec3;

import java.io.InputStreamReader;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;

final class CandleCakeFixture {
    static void verify(Path output, BlockGetter world) throws Exception {
        Files.createDirectories(output);
        JsonArray elements;
        try (var reader = new InputStreamReader(Objects.requireNonNull(CandleCakeFixture.class.getResourceAsStream(
                "/assets/minecraft/models/block/template_cake_with_candle.json")), StandardCharsets.UTF_8)) {
            elements = JsonParser.parseReader(reader).getAsJsonObject().getAsJsonArray("elements");
        }
        var rows = new ArrayList<>(List.of("block,lit,rawWickPatches,pointLights,cakeShadowFaces,wickHeightCm"));
        try (var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of())) {
            for (var block : BuiltInRegistries.BLOCK) {
                if (!(block instanceof CandleCakeBlock)) continue;
                String name = BuiltInRegistries.BLOCK.getKey(block).getPath();
                String candle = name.substring(0, name.length() - "_cake".length());
                var textures = new ArrayList<TerrainAtlas.Sprite>();
                var sprites = new HashMap<String, TextureAtlasSprite>();
                try {
                    for (String tex : List.of("cake_side", "cake_top", "cake_bottom", candle, candle + "_lit"))
                        sprites.put(tex, VanillaEmitterFixture.stockSprite(tex, textures.size() * 16, textures));
                    try (var atlas = TerrainAtlasCache.prepare(null, new TerrainAtlasCache.Layout(128, 16, 1),
                            textures, resources, TerrainReliefSettings.DISABLED)) {
                        for (boolean lit : List.of(false, true)) {
                            var state = block.defaultBlockState().setValue(CandleCakeBlock.LIT, lit);
                            var result = capture(world, state, elements, sprites, candle, atlas.emissionColors);
                            var wire = result.lights();
                            int count = wire.getShort(21);
                            if (count != (lit ? 1 : 0)) throw new AssertionError(name + " sources=" + count);
                            int height = 0;
                            if (lit) {
                                height = wire.getShort(33);
                                if (wire.get(28) != (byte)(128 | state.getLightEmission()) || wire.get(30) != 1
                                        || wire.getShort(43) != 0 || wire.getShort(45) != 36 || wire.get(38) != 127
                                        || height < 840 || height > 960 || result.raw() < 2
                                        || Math.abs(wire.getFloat(50) - result.power()) > 1e-6)
                                    throw new AssertionError(name + " wick geometry, energy or level");
                            }
                            rows.add(name + "," + lit + "," + result.raw() + "," + count + ",6," + (100.0 * height / 1024));
                            if (name.equals("candle_cake")) {
                                String label = lit ? "on" : "off";
                                byte[] bytes = new byte[wire.remaining()];
                                wire.get(bytes);
                                Files.write(output.resolve(label + ".bin"), bytes);
                                Files.write(output.resolve(label + "-faces.bin"), result.buckets());
                            }
                        }
                        if (name.equals("candle_cake")) {
                            var litState = block.defaultBlockState().setValue(CandleCakeBlock.LIT, true);
                            var fallback = capture(world, litState, elements, sprites, candle, Map.of()).lights();
                            if (fallback.get(30) != 1 || fallback.getShort(33) != 928 || fallback.getShort(43) != 0)
                                throw new AssertionError("missing atlas must place a single wick above the cake");
                            for (int i = 0; i < TerrainAtlas.TEXTURES.length; i++) {
                                var bytes = ByteBuffer.allocate(128 * 16 * 4);
                                TerrainAtlasCache.read(atlas.channel, bytes, TerrainAtlasCache.HEADER_BYTES + (long)i * bytes.capacity());
                                Files.write(output.resolve("atlas-" + TerrainAtlas.TEXTURES[i] + ".bgra"), bytes.array());
                            }
                            // A pack may separately light the frosting. It must retain its rectangular light and shadow geometry.
                            var colors = new HashMap<>(atlas.emissionColors);
                            var frosting = new SurfaceEmission.Tile(16,16);
                            for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) frosting.add(x,y,65025,0,0);
                            frosting.finish();
                            colors.put(sprites.get("cake_top").contents().name(), new TerrainEmission.Color(1,0,0,frosting));
                            var mixed = capture(world, litState, elements, sprites, candle, colors).lights();
                            if (mixed.get(30) != 2 || mixed.getShort(43) != 0 || mixed.getShort(43 + SurfaceEmission.PATCH_BYTES) <= 0)
                                throw new AssertionError("expected one wick and one frosting area light");
                            byte[] bytes = new byte[mixed.remaining()];
                            mixed.get(bytes);
                            Files.write(output.resolve("mixed.bin"), bytes);
                        }
                    }
                } finally { sprites.values().forEach(TextureAtlasSprite::close); }
            }
        }
        if (rows.size() != 35) throw new AssertionError("expected lit/unlit coverage for 17 candle cakes");
        Files.write(output.resolve("states.csv"), rows);
    }

    private record Result(ByteBuffer lights, byte[] buckets, int raw, double power) {}

    private static Result capture(BlockGetter world, BlockState state, JsonArray elements,
                                  Map<String, TextureAtlasSprite> sprites, String candle,
                                  Map<Identifier,TerrainEmission.Color> colors) {
        var capture = SectionCapture.begin(colors, false, true);
        try {
            boolean lit = state.getValue(CandleCakeBlock.LIT);
            capture.beginBlock(world, new BlockPos(8,5,8), state);
            var candleFaces = new ArrayList<Boolean>();
            int raw = 0;
            Vec3 energy = Vec3.ZERO;
            for (var entry : elements) {
                var element = entry.getAsJsonObject();
                for (var dir : Direction.values()) {
                    var side = element.getAsJsonObject("faces").getAsJsonObject(dir.getSerializedName());
                    if (side == null) continue;
                    String texture = side.get("texture").getAsString().substring(1);
                    boolean wick = texture.equals("candle");
                    var sprite = sprites.get(wick ? candle + (lit ? "_lit" : "") : "cake_" + texture);
                    var quad = VanillaEmitterFixture.face(sprite, element, dir);
                    if (wick && lit && colors.containsKey(sprite.contents().name())) {
                        var patches = colors.get(sprite.contents().name()).tile().patches(quad);
                        raw += patches.size();
                        for (var patch : patches) energy = energy.add(patch.energy());
                    }
                    int first = candleFaces.size() * 4;
                    capture.putModelQuad(List.of(), (x,y,z,q,instance) -> capture.selectLayer(ChunkSectionLayer.SOLID, first),
                            8,5,8,quad,new QuadInstance());
                    candleFaces.add(wick);
                }
            }
            byte[] buckets = capture.bucketsFor(ChunkSectionLayer.SOLID, candleFaces.size() * 4, new int[BridgeWire.TERRAIN_BUCKETS]);
            for (int i = 0; i < buckets.length; ++i) {
                int expected = candleFaces.get(i) && lit ? BridgeWire.CUTOUT | BridgeWire.FACE_VEGETATION : BridgeWire.SOLID;
                if ((buckets[i] & (SectionCapture.BUCKET_MASK | BridgeWire.FACE_VEGETATION)) != expected)
                    throw new AssertionError(state + " wrong caster on quad " + i);
            }
            return new Result(capture.encodeLights(1, SectionPos.of(0,0,0), true), buckets, raw,
                    Math.max(energy.x, Math.max(energy.y, energy.z)));
        } finally { SectionCapture.end(); }
    }
}
