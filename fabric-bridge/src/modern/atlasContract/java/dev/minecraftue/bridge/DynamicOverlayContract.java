package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.VertexConsumer;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.rendertype.LayeringTransform;
import net.minecraft.client.renderer.rendertype.TextureTransform;

import java.nio.ByteBuffer;
import java.util.List;

import static dev.minecraftue.bridge.BridgeWire.*;

final class DynamicOverlayContract {
    public static void main(String[] args) {
        TextureReadbackRetryContract.main(args);
        ParticleLightingContract.verify();
        verifySignTextNormalAndGlowingSeparation();
        verifyTextDisplayBackgroundVsText();
        verifyArmorTrimAndEnchantmentFoilMatching();
        verifyCoplanarEntityLayersAndOppositeFaces();
        verifyBannerSixteenLayersUniformLift();
        verifyEyesAndPaintingAndLegacyFallback();
        verifyEndPortalGatewayAndSpecialPipelines();
        verifyTextureTransformAndWaterMaskDiscard();
        System.out.println("Dynamic overlay contract passed");
    }

    private static void verifySignTextNormalAndGlowingSeparation() {
        var capture = new DynamicMeshCapture(new DynamicTextureStream());
        capture.beginSyntheticCapture(1024, DYNAMIC_EMISSION_LIGHT_MAX, true);
        // Simulate glowing sign front text: 8x outline (TEXT) and foreground (TEXT_POLYGON_OFFSET) at z = 0.5467.
        VertexConsumer outline = capture.openSyntheticSink(RenderPipelines.TEXT, LayeringTransform.NO_LAYERING, true, false);
        emitQuadNoNormal(outline, 0.20f, 0.70f, 0.30f, 0.60f, 0.5467f, 0xff);
        VertexConsumer foreground = capture.openSyntheticSink(RenderPipelines.TEXT_POLYGON_OFFSET, LayeringTransform.NO_LAYERING, true, false);
        emitQuadNoNormal(foreground, 0.21f, 0.70f, 0.31f, 0.60f, 0.5467f, 0xff);
        List<DynamicGeometry> parts = capture.finishSyntheticCapture(0);
        check(parts.size() == 2, "expected separate outline and foreground parts");

        DynamicGeometry outGeo = parts.get(0);
        DynamicGeometry fgGeo = parts.get(1);
        int expectedBlend = BLEND_MASKED | (DYNAMIC_EMISSION_LIGHT_MAX << DYNAMIC_EMISSION_SHIFT)
                | DYNAMIC_NO_SHADOW | DYNAMIC_TEXT_SURFACE;
        check(outGeo.blend() == expectedBlend, "outline blend mismatch: " + outGeo.blend());
        check(fgGeo.blend() == expectedBlend, "foreground blend mismatch: " + fgGeo.blend());

        // Geometric normal must point strictly outward (+Z), not default +Y.
        check(normalZ(outGeo.vertices(), 0) == 127 && normalY(outGeo.vertices(), 0) == 0,
                "outline normal must be reconstructed to +Z");
        check(normalZ(fgGeo.vertices(), 0) == 127 && normalY(fgGeo.vertices(), 0) == 0,
                "foreground normal must be reconstructed to +Z");

        float outZ = vertexZ(outGeo.vertices(), 0);
        float fgZ = vertexZ(fgGeo.vertices(), 0);
        checkNear(outZ, 0.5467f + 0.0005f, 1e-5f, "outline should shift +0.05 cm outward");
        checkNear(fgZ, 0.5467f + 0.0020f, 1e-5f, "foreground should shift +0.20 cm outward");
        check(fgZ - outZ >= 0.0014f, "foreground must cleanly clear glowing outline");
    }

    private static void verifyTextDisplayBackgroundVsText() {
        var capture = new DynamicMeshCapture(new DynamicTextureStream());
        capture.beginSyntheticCapture(1024, 0, true);
        VertexConsumer bg = capture.openSyntheticBackground();
        // TextDisplay uses negative uniform scale so viewer is on -Z; emit quad facing -Z.
        emitQuadFacingNegZ(bg, -0.5f, 0.5f, 0.5f, -0.5f, 0.00025f);
        VertexConsumer text = capture.openSyntheticSink(RenderPipelines.TEXT_POLYGON_OFFSET, LayeringTransform.NO_LAYERING, true, false);
        emitQuadFacingNegZ(text, -0.4f, 0.4f, 0.4f, -0.4f, 0.0f);
        List<DynamicGeometry> parts = capture.finishSyntheticCapture(0);
        check(parts.size() == 2, "expected background and text parts");

        DynamicGeometry bgGeo = parts.get(0);
        DynamicGeometry textGeo = parts.get(1);
        check(bgGeo.blend() == (BLEND_ALPHA | DYNAMIC_NO_SHADOW), "background must stay alpha no-shadow sortLayer 0");
        check(textGeo.blend() == (BLEND_MASKED | DYNAMIC_NO_SHADOW | DYNAMIC_TEXT_SURFACE),
                "TextDisplay text must use depth-writing text masked surface");
        check(normalZ(bgGeo.vertices(), 0) == -127, "TextDisplay background normal must point -Z");
        check(normalZ(textGeo.vertices(), 0) == -127, "TextDisplay text normal must point -Z");
        checkNear(vertexZ(bgGeo.vertices(), 0), 0.00025f, 1e-5f, "background stays at base plane");
        checkNear(vertexZ(textGeo.vertices(), 0), -0.0020f, 1e-5f, "text shifts toward -Z viewer by 0.20 cm");
    }

    private static void verifyArmorTrimAndEnchantmentFoilMatching() {
        var capture = new DynamicMeshCapture(new DynamicTextureStream());
        capture.beginSyntheticCapture(1024, 0, true);
        VertexConsumer armor = capture.openSyntheticSink(RenderPipelines.ARMOR_CUTOUT_NO_CULL,
                LayeringTransform.VIEW_OFFSET_Z_LAYERING, false, false);
        emitQuadWithNormal(armor, 0.0f, 1.0f, 1.0f, 0.0f, 0.5f, 0, 0, 1);
        VertexConsumer trim = capture.openSyntheticSink(RenderPipelines.ARMOR_DECAL_CUTOUT_NO_CULL,
                LayeringTransform.VIEW_OFFSET_Z_LAYERING, false, false);
        emitQuadWithNormal(trim, 0.0f, 1.0f, 1.0f, 0.0f, 0.5f, 0, 0, 1);
        VertexConsumer foil = capture.openSyntheticSink(RenderPipelines.GLINT,
                LayeringTransform.VIEW_OFFSET_Z_LAYERING, true, true);
        emitQuadWithNormal(foil, 0.0f, 1.0f, 1.0f, 0.0f, 0.5f, 0, 0, 1);
        List<DynamicGeometry> parts = capture.finishSyntheticCapture(200);
        check(parts.size() == 2, "expected armor and trim parts (foil merges into glint byte)");

        DynamicGeometry armorGeo = parts.get(0);
        DynamicGeometry trimGeo = parts.get(1);
        check((armorGeo.blend() & DYNAMIC_NO_SHADOW) == 0, "base armor keeps shadows");
        check((trimGeo.blend() & DYNAMIC_NO_SHADOW) != 0, "armor trim decal disables redundant shadows");
        check(glintByte(armorGeo.vertices(), 0) == 200, "enchanted armor must preserve glint match before offset");
        check(glintByte(trimGeo.vertices(), 0) == 200, "armor trim preserves glint match");
        float armorZ = vertexZ(armorGeo.vertices(), 0);
        float trimZ = vertexZ(trimGeo.vertices(), 0);
        checkNear(armorZ, 0.5f + 0.0008f, 1e-5f, "armor lifts +0.08 cm via VIEW_OFFSET_Z_LAYERING");
        checkNear(trimZ, 0.5f + 0.0016f + 0.0006f, 1e-5f, "armor trim clears armor via EQUAL + coplanar stack");
        check(trimZ - armorZ >= 0.0013f, "trim must sit strictly outside base armor");
    }

    private static void verifyCoplanarEntityLayersAndOppositeFaces() {
        var capture = new DynamicMeshCapture(new DynamicTextureStream());
        capture.beginSyntheticCapture(1024, 0, true);
        // Villager body + biome + profession + badge on exact same quad, plus an opposite-facing quad at same plane.
        for (int layer = 0; layer < 4; layer++) {
            VertexConsumer sink = capture.openSyntheticSink(RenderPipelines.ENTITY_CUTOUT, LayeringTransform.NO_LAYERING, false, false);
            emitQuadWithNormal(sink, 0.0f, 1.0f, 1.0f, 0.0f, 0.25f, 0, 0, 1);
        }
        VertexConsumer opposite = capture.openSyntheticSink(RenderPipelines.ENTITY_CUTOUT, LayeringTransform.NO_LAYERING, false, false);
        emitQuadWithNormal(opposite, 0.0f, 1.0f, 1.0f, 0.0f, 0.25f, 0, 0, -1);
        List<DynamicGeometry> parts = capture.finishSyntheticCapture(0);
        check(parts.size() == 5, "expected 4 villager layers + 1 opposite face");
        for (int i = 0; i < 4; i++) {
            checkNear(vertexZ(parts.get(i).vertices(), 0), 0.25f + i * 0.0006f, 1e-5f,
                    "coplanar entity layer " + i + " should step +0.06 cm");
        }
        checkNear(vertexZ(parts.get(4).vertices(), 0), 0.25f, 1e-5f,
                "opposite-facing quad must not collide with front coplanar stack");
    }

    private static void verifyBannerSixteenLayersUniformLift() {
        var capture = new DynamicMeshCapture(new DynamicTextureStream());
        capture.beginSyntheticCapture(4096, 0, true);
        VertexConsumer base = capture.openSyntheticSink(RenderPipelines.ENTITY_SOLID, LayeringTransform.NO_LAYERING, false, false);
        emitQuadWithNormal(base, 0.0f, 1.0f, 1.0f, 0.0f, 0.1f, 0, 0, 1);
        VertexConsumer patterns = capture.openSyntheticSink(RenderPipelines.BANNER_PATTERN, LayeringTransform.NO_LAYERING, true, false);
        for (int layer = 0; layer < 16; layer++) {
            emitQuadWithNormal(patterns, 0.0f, 1.0f, 1.0f, 0.0f, 0.1f, 0, 0, 1);
        }
        List<DynamicGeometry> parts = capture.finishSyntheticCapture(0);
        check(parts.size() == 2, "expected base banner + single combined pattern draw");
        DynamicGeometry patternGeo = parts.get(1);
        check(patternGeo.blend() == (BLEND_ALPHA | DYNAMIC_NO_SHADOW | (1 << DYNAMIC_SORT_LAYER_SHIFT)),
                "banner pattern blend mismatch");
        checkNear(vertexZ(parts.get(0).vertices(), 0), 0.1f, 1e-5f, "banner base unshifted");
        for (int layer = 0; layer < 16; layer++) {
            checkNear(vertexZ(patternGeo.vertices(), layer * 4), 0.1f + 0.0008f, 1e-5f,
                    "banner pattern layer " + layer + " must share uniform +0.08 cm lift without thickening");
        }
    }

    private static void verifyEyesAndPaintingAndLegacyFallback() {
        var capture = new DynamicMeshCapture(new DynamicTextureStream());
        capture.beginSyntheticCapture(1024, 0, true);
        VertexConsumer body = capture.openSyntheticSink(RenderPipelines.ENTITY_CUTOUT, LayeringTransform.NO_LAYERING, false, false);
        emitQuadWithNormal(body, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0, 0, 1);
        VertexConsumer eyes = capture.openSyntheticSink(RenderPipelines.EYES, LayeringTransform.NO_LAYERING, true, false);
        emitQuadWithNormal(eyes, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0, 0, 1);
        VertexConsumer painting = capture.openSyntheticSink(RenderPipelines.ENTITY_SOLID_Z_OFFSET_FORWARD,
                LayeringTransform.VIEW_OFFSET_Z_LAYERING_FORWARD, false, false);
        emitQuadWithNormal(painting, 2.0f, 3.0f, 3.0f, 2.0f, 0.0f, 0, 0, 1);
        List<DynamicGeometry> parts = capture.finishSyntheticCapture(0);
        DynamicGeometry eyesGeo = parts.get(1);
        check(eyesGeo.blend() == (BLEND_ALPHA | (DYNAMIC_EMISSION_FULLBRIGHT << DYNAMIC_EMISSION_SHIFT)
                | DYNAMIC_NO_SHADOW | (1 << DYNAMIC_SORT_LAYER_SHIFT)), "eyes blend mismatch");
        checkNear(vertexZ(eyesGeo.vertices(), 0), 0.0008f + 0.0006f, 1e-5f, "eyes lift cleanly off body");
        checkNear(vertexZ(parts.get(2).vertices(), 0), 0.0015f, 1e-5f, "painting lifts +0.15 cm forward");

        // Legacy UE without CAP_DYNAMIC_RENDER_STATES must never receive new blend flag bits.
        capture.beginSyntheticCapture(1024, 0, false);
        VertexConsumer legacyText = capture.openSyntheticSink(RenderPipelines.TEXT_POLYGON_OFFSET, LayeringTransform.NO_LAYERING, true, false);
        emitQuadNoNormal(legacyText, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0xff);
        List<DynamicGeometry> legacy = capture.finishSyntheticCapture(0);
        check(legacy.get(0).blend() == BLEND_ALPHA, "legacy blend must remain plain BLEND_ALPHA");
        checkNear(vertexZ(legacy.get(0).vertices(), 0), 0.0020f, 1e-5f, "legacy geometry still benefits from offset");
    }

    private static void verifyEndPortalGatewayAndSpecialPipelines() {
        var capture = new DynamicMeshCapture(new DynamicTextureStream());
        capture.beginSyntheticCapture(2048, 0, true, true);
        // End Portal: position-only quad, two textures (end_sky=11, end_portal=12).
        VertexConsumer portal = capture.openSyntheticSink(RenderPipelines.END_PORTAL, LayeringTransform.NO_LAYERING,
                TextureTransform.DEFAULT_TEXTURING, false, false, 11, 12);
        emitPositionOnlyQuad(portal, 0.0f, 0.75f, 0.0f, 1.0f, 1.0f);
        // End Gateway: position-only quad, two textures (end_sky=11, end_portal=12).
        VertexConsumer gateway = capture.openSyntheticSink(RenderPipelines.END_GATEWAY, LayeringTransform.NO_LAYERING,
                TextureTransform.DEFAULT_TEXTURING, false, false, 11, 12);
        emitPositionOnlyQuad(gateway, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f);
        // Additive energy swirl (charged creeper / wither armor) and dragon rays.
        VertexConsumer swirl = capture.openSyntheticSink(RenderPipelines.ENERGY_SWIRL, LayeringTransform.NO_LAYERING,
                new TextureTransform.OffsetTextureTransform(0.25f, 0.5f), true, false, 20, 0);
        emitQuadWithNormal(swirl, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0, 0, 1);
        VertexConsumer rays = capture.openSyntheticSink(RenderPipelines.DRAGON_RAYS, LayeringTransform.NO_LAYERING,
                TextureTransform.DEFAULT_TEXTURING, true, false, DYNAMIC_WHITE, 0);
        emitQuadWithNormal(rays, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0, 0, 1);
        // Gateway/unlit beacon beams (opaque + translucent).
        VertexConsumer beamOpaque = capture.openSyntheticSink(RenderPipelines.BEACON_BEAM_OPAQUE, LayeringTransform.NO_LAYERING,
                TextureTransform.DEFAULT_TEXTURING, false, false, 21, 0);
        emitQuadWithNormal(beamOpaque, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0, 0, 1);
        VertexConsumer beamAlpha = capture.openSyntheticSink(RenderPipelines.BEACON_BEAM_TRANSLUCENT, LayeringTransform.NO_LAYERING,
                TextureTransform.DEFAULT_TEXTURING, true, false, 21, 0);
        emitQuadWithNormal(beamAlpha, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0, 0, 1);

        List<DynamicGeometry> parts = capture.finishSyntheticCapture(0);
        check(parts.size() == 6, "expected 6 special pipeline parts, got " + parts.size());

        DynamicGeometry portalGeo = parts.get(0);
        check(portalGeo.shaderKind() == DYNAMIC_SHADER_END_PORTAL, "end portal shaderKind mismatch");
        check(portalGeo.texture() == 11 && portalGeo.secondaryTexture() == 12, "end portal must preserve Sampler0 and Sampler1");
        check(portalGeo.blend() == (BLEND_MASKED | DYNAMIC_NO_SHADOW), "end portal must be unshadowed masked");
        ByteBuffer encodedPortal = portalGeo.encode(7, DYNAMIC_WORLD, 42);
        // Frame: 4 length + 1 type + 19 base header + 5 special ext + 4 * 30 vertex bytes
        int expectedPayload = 1 + DYNAMIC_MESH_HEADER_BYTES + DYNAMIC_MESH_SPECIAL_EXT_BYTES + 4 * DYNAMIC_VERTEX_BYTES;
        check(encodedPortal.getInt(0) == expectedPayload, "encoded special mesh payload size mismatch");
        check(encodedPortal.get(5 + DYNAMIC_MESH_HEADER_BYTES) == DYNAMIC_SHADER_END_PORTAL, "encoded shaderKind mismatch");
        check(encodedPortal.getInt(5 + DYNAMIC_MESH_HEADER_BYTES + 1) == 12, "encoded secondaryTexture mismatch");

        DynamicGeometry gatewayGeo = parts.get(1);
        check(gatewayGeo.shaderKind() == DYNAMIC_SHADER_END_GATEWAY, "end gateway shaderKind mismatch");
        check(gatewayGeo.texture() == 11 && gatewayGeo.secondaryTexture() == 12, "end gateway dual textures mismatch");

        DynamicGeometry swirlGeo = parts.get(2);
        check(swirlGeo.shaderKind() == DYNAMIC_SHADER_ADDITIVE, "energy swirl must use additive shader");
        check((swirlGeo.blend() & DYNAMIC_NO_SHADOW) != 0, "energy swirl must not cast shadows");
        checkNear(vertexU(swirlGeo.vertices(), 0), 0.25f, 1e-5f, "energy swirl U offset applied");
        checkNear(vertexV(swirlGeo.vertices(), 0), 0.50f, 1e-5f, "energy swirl V offset applied");

        DynamicGeometry raysGeo = parts.get(3);
        check(raysGeo.shaderKind() == DYNAMIC_SHADER_ADDITIVE, "dragon rays must use additive shader");

        DynamicGeometry beamOpaqueGeo = parts.get(4);
        DynamicGeometry beamAlphaGeo = parts.get(5);
        check(beamOpaqueGeo.shaderKind() == DYNAMIC_SHADER_UNLIT, "opaque beam must use unlit shader");
        check(beamOpaqueGeo.blend() == (BLEND_MASKED | DYNAMIC_NO_SHADOW), "opaque beam must stay masked and unshadowed");
        check(beamAlphaGeo.shaderKind() == DYNAMIC_SHADER_UNLIT, "translucent beam must use unlit shader");
        check((beamAlphaGeo.blend() & BLEND_ALPHA) != 0 && (beamAlphaGeo.blend() & DYNAMIC_NO_SHADOW) != 0,
                "translucent beam must stay alpha and unshadowed");

        // Legacy UE without CAP_DYNAMIC_SPECIAL_MATERIALS must stay on 19-byte DynamicMesh header.
        capture.beginSyntheticCapture(1024, 0, true, false);
        VertexConsumer legacyPortal = capture.openSyntheticSink(RenderPipelines.END_PORTAL, LayeringTransform.NO_LAYERING,
                TextureTransform.DEFAULT_TEXTURING, false, false, 11, 12);
        emitPositionOnlyQuad(legacyPortal, 0.0f, 0.75f, 0.0f, 1.0f, 1.0f);
        List<DynamicGeometry> legacyParts = capture.finishSyntheticCapture(0);
        check(legacyParts.size() == 1, "legacy portal fallback should emit 1 part");
        DynamicGeometry legacyGeo = legacyParts.get(0);
        check(legacyGeo.shaderKind() == DYNAMIC_SHADER_STANDARD && legacyGeo.secondaryTexture() == DYNAMIC_WHITE,
                "legacy UE must not receive special shader or secondary texture");
        ByteBuffer legacyEncoded = legacyGeo.encode(7, DYNAMIC_WORLD, 43);
        check(legacyEncoded.getInt(0) == 1 + DYNAMIC_MESH_HEADER_BYTES + 4 * DYNAMIC_VERTEX_BYTES,
                "legacy encoded mesh must use 19-byte header");
    }

    private static void verifyTextureTransformAndWaterMaskDiscard() {
        var capture = new DynamicMeshCapture(new DynamicTextureStream());
        capture.beginSyntheticCapture(1024, 0, true, true);
        // Water mask (boat interior) writes depth only and must be discarded.
        VertexConsumer waterMask = capture.openSyntheticSink(RenderPipelines.WATER_MASK, LayeringTransform.NO_LAYERING,
                TextureTransform.DEFAULT_TEXTURING, false, false, DYNAMIC_WHITE, DYNAMIC_WHITE);
        emitPositionOnlyQuad(waterMask, 0.0f, 0.5f, 0.0f, 1.0f, 1.0f);
        // Breeze wind scrolls UVs via OffsetTextureTransform on a standard translucent pipeline.
        VertexConsumer breeze = capture.openSyntheticSink(RenderPipelines.BREEZE_WIND, LayeringTransform.NO_LAYERING,
                new TextureTransform.OffsetTextureTransform(0.375f, 0.0f), true, false, 30, 0);
        emitQuadWithNormal(breeze, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0, 0, 1);

        List<DynamicGeometry> parts = capture.finishSyntheticCapture(0);
        check(parts.size() == 1, "WATER_MASK must be discarded leaving only breeze wind, got " + parts.size());
        DynamicGeometry breezeGeo = parts.get(0);
        check(breezeGeo.shaderKind() == DYNAMIC_SHADER_STANDARD, "breeze wind stays on standard translucent shader");
        checkNear(vertexU(breezeGeo.vertices(), 0), 0.375f, 1e-5f, "breeze wind U0 shifted");
        checkNear(vertexU(breezeGeo.vertices(), 2), 1.375f, 1e-5f, "breeze wind U2 shifted");
        checkNear(vertexV(breezeGeo.vertices(), 1), 1.0f, 1e-5f, "breeze wind V1 unchanged");
    }

    private static void emitPositionOnlyQuad(VertexConsumer out, float x0, float y, float z0, float x1, float z1) {
        out.addVertex(x0, y, z0);
        out.addVertex(x0, y, z1);
        out.addVertex(x1, y, z1);
        out.addVertex(x1, y, z0);
    }

    private static void emitQuadNoNormal(VertexConsumer out, float x0, float yTop, float x1, float yBot, float z, int light) {
        int block = (light & 15) << 4;
        int sky = ((light >>> 4) & 15) << 4;
        // Same CCW winding as BakedSheetGlyph on sign front (+Z outward): top-left, bottom-left, bottom-right, top-right.
        out.addVertex(x0, yTop, z).setColor(0xffffffff).setUv(0, 0).setUv2(block, sky);
        out.addVertex(x0, yBot, z).setColor(0xffffffff).setUv(0, 1).setUv2(block, sky);
        out.addVertex(x1, yBot, z).setColor(0xffffffff).setUv(1, 1).setUv2(block, sky);
        out.addVertex(x1, yTop, z).setColor(0xffffffff).setUv(1, 0).setUv2(block, sky);
    }

    private static void emitQuadFacingNegZ(VertexConsumer out, float x0, float yTop, float x1, float yBot, float z) {
        // CCW when viewed from -Z (same as TextDisplayRenderer with negative uniform scale).
        out.addVertex(x1, yTop, z).setColor(0xffffffff).setUv(0, 0).setUv2(240, 240);
        out.addVertex(x1, yBot, z).setColor(0xffffffff).setUv(0, 1).setUv2(240, 240);
        out.addVertex(x0, yBot, z).setColor(0xffffffff).setUv(1, 1).setUv2(240, 240);
        out.addVertex(x0, yTop, z).setColor(0xffffffff).setUv(1, 0).setUv2(240, 240);
    }

    private static void emitQuadWithNormal(VertexConsumer out, float x0, float yTop, float x1, float yBot, float z,
                                           float nx, float ny, float nz) {
        out.addVertex(x0, yTop, z).setColor(0xffffffff).setUv(0, 0).setUv2(240, 240).setNormal(nx, ny, nz);
        out.addVertex(x0, yBot, z).setColor(0xffffffff).setUv(0, 1).setUv2(240, 240).setNormal(nx, ny, nz);
        out.addVertex(x1, yBot, z).setColor(0xffffffff).setUv(1, 1).setUv2(240, 240).setNormal(nx, ny, nz);
        out.addVertex(x1, yTop, z).setColor(0xffffffff).setUv(1, 0).setUv2(240, 240).setNormal(nx, ny, nz);
    }

    private static float vertexZ(ByteBuffer vertices, int vertexIndex) {
        return vertices.getFloat(vertexIndex * DYNAMIC_VERTEX_BYTES + 8);
    }

    private static float vertexU(ByteBuffer vertices, int vertexIndex) {
        return vertices.getFloat(vertexIndex * DYNAMIC_VERTEX_BYTES + 12);
    }

    private static float vertexV(ByteBuffer vertices, int vertexIndex) {
        return vertices.getFloat(vertexIndex * DYNAMIC_VERTEX_BYTES + 16);
    }

    private static byte normalY(ByteBuffer vertices, int vertexIndex) {
        return vertices.get(vertexIndex * DYNAMIC_VERTEX_BYTES + 25);
    }

    private static byte normalZ(ByteBuffer vertices, int vertexIndex) {
        return vertices.get(vertexIndex * DYNAMIC_VERTEX_BYTES + 26);
    }

    private static int glintByte(ByteBuffer vertices, int vertexIndex) {
        return Byte.toUnsignedInt(vertices.get(vertexIndex * DYNAMIC_VERTEX_BYTES + 29));
    }

    private static void checkNear(float actual, float expected, float eps, String message) {
        if (Math.abs(actual - expected) > eps) {
            throw new AssertionError(message + " (expected " + expected + ", got " + actual + ")");
        }
    }

    private static void check(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }
}
