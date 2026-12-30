package dev.minecraftue.bridge;

import net.minecraft.client.renderer.RenderType;
import net.minecraft.client.renderer.block.model.BakedQuad;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.core.Direction;

import java.util.Arrays;

abstract class LegacySectionLighting extends SectionLightingChecks {
    static void checkLighting(java.util.function.Supplier<SpriteContents> spriteFactory) {
        var origin = checkWorld();
        HeldItemEmissionContract.verify();
        testVegetationBuckets(origin, RenderType.cutout());
        testVegetationBuckets(origin, RenderType.cutoutMipped());
        check(McLayers.translucent(RenderType.translucent()) && McLayers.translucent(RenderType.tripwire()),
                "immediate translucent layers");
        try (var contents = spriteFactory.get()) {
            check(Arrays.equals(McAtlas.frames(contents), new int[] {0}), "static first sprite frame");
            var sprite = new TextureAtlasSprite(TextureAtlas.LOCATION_BLOCKS, contents, 32, 32, 16, 0) {};
            check(McAtlas.padding(sprite) == 0, "vanilla atlas has no padding");
            checkQuad(sprite);
        }
        System.out.println("Legacy section lights, packed UVs, frame origin, winding and per-corner lighting passed.");
    }

    private static void checkQuad(TextureAtlasSprite sprite) {
        int[] vertices = new int[32];
        long[] nextUv = new long[4];
        for (int i = 0; i < 4; i++) {
            int base = i * 8;
            vertices[base] = Float.floatToIntBits(i == 1 || i == 2 ? 1 : 0);
            vertices[base + 1] = Float.floatToIntBits(i < 2 ? 0 : 1);
            vertices[base + 2] = Float.floatToIntBits(0.25f);
            vertices[base + 3] = 0xff0066aa;
            vertices[base + 4] = Float.floatToIntBits(i / 4f);
            vertices[base + 5] = Float.floatToIntBits(1 - i / 4f);
            vertices[base + 6] = 0xf00000 | i * 4 << 4;
            nextUv[i] = PackedUv.pack(i / 8f, 0.1f);
        }
        var quad = new BakedQuad(vertices, 2, Direction.SOUTH, sprite, true);
        var material = McQuads.material(quad);
        check(material.isTinted() && material.tintIndex() == 2 && material.lightEmission() == 12
                && material.sprite() == sprite, "tint, emissive nibbles and sprite");
        var edited = McQuads.withUv(quad, nextUv);
        var back = McQuads.reverse(edited);
        var light = new QuadLighting(new float[]{1, .25f, .5f, .75f}, 1, 1, 1, 1, new int[]{1, 2, 3, 4}, 0, false);
        var reversed = new QuadLighting();
        McQuads.reverseLight(light, reversed);
        for (int i = 0; i < 4; i++) {
            int src = (4 - i) % 4;
            check(McQuads.position(back, i).equals(McQuads.position(quad, src)), "reversed XYZ " + i);
            check(McQuads.uv(back, i) == nextUv[src] && PackedUv.unpackU(McQuads.uv(quad, i)) == i / 4f,
                    "UV replacement preserves the original model");
            check(back.getVertices()[i * 8 + 6] == vertices[src * 8 + 6]
                    && reversed.getColor(i) == light.getColor(src), "light and AO follow the reversed corners");
        }
        check(back.getDirection() == Direction.NORTH && back.isShade(), "reversed normal and shade");
    }
}
