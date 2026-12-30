package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import dev.minecraftue.api.Material;
import net.minecraft.world.entity.HumanoidArm;
import net.minecraft.world.item.Item;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.item.Items;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.List;
import java.util.Objects;
import java.util.stream.IntStream;

import static dev.minecraftue.bridge.BridgeWire.*;

/** Runs against the installed game's actual item sprites, with a mirrored UV and a shared atlas draw. */
final class HeldItemEmissionContract {
    private static final int V = DYNAMIC_VERTEX_BYTES;
    private static final int GLOW = Material.EmissionMode.MAX.wireValue() << DYNAMIC_EMISSION_SHIFT;

    static void verify() {
        check(HeldItemEmission.spriteId(new ItemStack(Items.STICK), HumanoidArm.RIGHT) == null, "stick");
        check(HeldItemEmission.spriteId(new ItemStack(Items.REDSTONE_LAMP), HumanoidArm.LEFT) == null, "unlit lamp");
        verify(Items.TORCH, "block/torch", 4);
        verify(Items.SOUL_TORCH, "block/soul_torch", 4);
        verify(Items.LANTERN, "item/lantern", 20);
        verify(Items.SOUL_LANTERN, "item/soul_lantern", 20);
        verify(Items.LAVA_BUCKET, "item/lava_bucket", 32);
        verify(Items.SEA_LANTERN, "block/sea_lantern", 256);
        verify(Items.END_ROD, "block/end_rod", 34);
        verify(Items.CAMPFIRE, "item/campfire", 50);
        System.out.println("Held item emission, sprite coverage and budget checks passed.");
    }

    private static void verify(Item item, String path, int litPixels) {
        var id = HeldItemEmission.spriteId(new ItemStack(item), HumanoidArm.LEFT);
        check(McResources.vanilla(path).equals(id), path + " must be a held light");
        try (var input = HeldItemEmissionContract.class.getResourceAsStream("/assets/minecraft/textures/" + path + ".png");
             var image = NativeImage.read(Objects.requireNonNull(input))) {
            int[] frames = IntStream.range(0, image.getHeight() / 16).toArray();
            var sprite = new TerrainAtlas.Sprite(id, new NativeImage[] {image}, 16, 16, 16, 16, 0, 0, 0, frames);
            var mask = HeldItemEmission.mask(sprite, .25f, .25f, .5f, .5f);
            var verts = ByteBuffer.allocate(8*V);
            quad(verts, .5f); // another item sharing the atlas
            quad(verts, .25f);
            var draw = new DynamicGeometry(11, BLEND_ALPHA, 4, verts.flip().asReadOnlyBuffer());
            var skin = new DynamicGeometry(12, BLEND_MASKED, 4, verts.asReadOnlyBuffer());
            var original = List.of(draw, skin);
            var result = HeldItemEmission.apply(original, tex -> tex == 11 ? mask : null, 8192, false);
            check(result.get(result.size()-1) == skin, path + " player skin");
            check(result.get(0).blend() == BLEND_ALPHA && result.get(0).vertices().equals(verts.slice(0, 4*V)),
                    path + " unrelated atlas UV");
            float area = 0, litArea = 0;
            for (var part : result) {
                if (part == skin || part.blend() == BLEND_ALPHA) continue;
                check(part.texture() == 11 && (part.blend() == BLEND_MASKED || part.blend() == GLOW), path + " flags");
                var data = part.vertices();
                for (int i = 0; i < data.limit(); i += 4*V) {
                    float a = (data.getFloat(i+V) - data.getFloat(i)) * (data.getFloat(i+3*V+4) - data.getFloat(i+4));
                    check(a > 0, path + " winding");
                    area += a;
                    if (part.blend() == GLOW) litArea += a;
                    for (int j = i; j < i+4*V; j += V) {
                        check(data.getFloat(j+12) == .5f - data.getFloat(j+4)/64
                                && data.getFloat(j+16) == .25f + data.getFloat(j)/64, path + " UV orientation");
                        check(data.getLong(j+20) == verts.getLong(20) && data.getShort(j+28) == verts.getShort(28),
                                path + " tint, normal, light, overlay, foil");
                    }
                }
            }
            check(area == 256 && litArea == litPixels, path + " area=" + area + " glow=" + litArea);
            if (litPixels < 256)
                check(HeldItemEmission.apply(original, tex -> mask, 16, false) == original, path + " vertex budget");
            if (item == Items.LAVA_BUCKET) verifyDualBucket(mask);
            TestTextures.pixel(image, 0, 0, 0x80ffffff);
            check(HeldItemEmission.mask(sprite, .25f, .25f, .5f, .5f).tiles().isEmpty(),
                    path + " partially translucent replacement texture");
        } catch (IOException failure) {
            throw new AssertionError(path, failure);
        }
    }

    private static void verifyDualBucket(HeldItemEmission.Mask mask) {
        ByteBuffer twoBuckets = ByteBuffer.allocate(4*4*V);
        for (int i = 0; i < 4; i++) quad(twoBuckets, .25f);
        var data = twoBuckets.flip().asReadOnlyBuffer();
        int ordered = DYNAMIC_NO_SHADOW | (1 << DYNAMIC_SORT_LAYER_SHIFT);
        for (int flags : new int[] {BLEND_MASKED, BLEND_ALPHA, DYNAMIC_NO_SHADOW, BLEND_ALPHA | ordered}) {
            var original = List.of(new DynamicGeometry(11, flags, 4, data));
            var result = HeldItemEmission.apply(original, tex -> mask, MAX_DYNAMIC_LOCAL_PLAYER_VERTICES, true);
            int expected = flags & ~BLEND_ALPHA;
            check(result.size() == 2 && result.get(0).blend() == expected && result.get(1).blend() == (expected | GLOW),
                    "dual buckets retain shadow and layer bits " + flags);
            check(result.get(0).vertexCount() + result.get(1).vertexCount() <= MAX_DYNAMIC_LOCAL_PLAYER_VERTICES,
                    "dual buckets stay within player budget");
            check(HeldItemEmission.apply(original, tex -> mask, 16, true) == original, "dual budget rollback");
        }
        for (int special : new int[] {DYNAMIC_TEXT_SURFACE, GLOW, DYNAMIC_EMISSION_FULLBRIGHT << DYNAMIC_EMISSION_SHIFT}) {
            var original = List.of(new DynamicGeometry(11, special, 4, data));
            check(HeldItemEmission.apply(original, tex -> mask, 8192, true) == original, "authored layer " + special);
        }
    }

    private static void quad(ByteBuffer data, float uv) {
        for (int j = 0; j < 4; j++) {
            float x = j == 1 || j == 2 ? 16 : 0, y = j >= 2 ? 16 : 0;
            data.putFloat(x).putFloat(y).putFloat(0).putFloat(uv + .25f - y/64).putFloat(uv + x/64)
                    .putInt(0x123456ff).putInt(0x00007f42).putShort((short) 0x7315);
        }
    }

    private static void check(boolean ok, String message) {
        if (!ok) throw new AssertionError(message);
    }
}
