package dev.minecraftue.bridge.pipeline;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import net.minecraft.client.gui.GuiPipeline;
import net.minecraft.client.renderer.pipeline.variant.EntityRenderPipelineVariant;
import net.minecraft.client.renderer.pipeline.variant.ItemRenderPipelineVariant;
import net.minecraft.client.renderer.pipeline.variant.ParticleRenderPipelineVariant;
import net.minecraft.client.renderer.pipeline.variant.TextRenderPipelineVariant;

import static net.minecraft.client.renderer.pipeline.RenderPipelines.*;

/**
 * The 26.4 factories cache pipelines by parameters. Use the same non-OIT permutations as
 * RenderType so capture can retain its identity comparisons even when OIT is enabled.
 */
public final class RenderPipelines {
    private RenderPipelines() {}

    public static final GuiPipeline GUI_TEXTURED = GuiPipeline.TEXTURED;
    public static final RenderPipeline WATER_MASK = net.minecraft.client.renderer.pipeline.RenderPipelines.WATER_MASK;
    public static final RenderPipeline GLINT = net.minecraft.client.renderer.pipeline.RenderPipelines.GLINT;
    public static final RenderPipeline ITEM_TRANSLUCENT = item(new ItemParameters(ItemRenderPipelineVariant.TRANSLUCENT, null));
    public static final RenderPipeline OPAQUE_PARTICLE = particle(new ParticleParameters(ParticleRenderPipelineVariant.OPAQUE, null));
    public static final RenderPipeline BEACON_BEAM_OPAQUE = beaconBeam(new BeaconBeamParameters(false, null));
    public static final RenderPipeline BEACON_BEAM_TRANSLUCENT = beaconBeam(new BeaconBeamParameters(true, null));
    public static final RenderPipeline END_PORTAL = endPortal(new EndPortalParameters(false, false));
    public static final RenderPipeline END_GATEWAY = endPortal(new EndPortalParameters(true, false));
    public static final RenderPipeline LIGHTNING = additiveVisualEffect(new AdditiveVisualEffectParameters(PrimitiveTopology.QUADS, null));
    public static final RenderPipeline DRAGON_RAYS = additiveVisualEffect(new AdditiveVisualEffectParameters(PrimitiveTopology.TRIANGLES, null));
    public static final RenderPipeline ENTITY_CUTOUT = model(EntityRenderPipelineVariant.CUTOUT);
    public static final RenderPipeline ENTITY_SOLID = model(EntityRenderPipelineVariant.SOLID);
    public static final RenderPipeline ENTITY_TRANSLUCENT_CULL = model(EntityRenderPipelineVariant.TRANSLUCENT_CULL);
    public static final RenderPipeline ENTITY_TRANSLUCENT_EMISSIVE = model(EntityRenderPipelineVariant.TRANSLUCENT_EMISSIVE);
    public static final RenderPipeline ARMOR_CUTOUT_NO_CULL = model(EntityRenderPipelineVariant.ARMOR_CUTOUT_NO_CULL);
    public static final RenderPipeline ARMOR_DECAL_CUTOUT_NO_CULL = model(EntityRenderPipelineVariant.ARMOR_DECAL_CUTOUT_NO_CULL);
    public static final RenderPipeline EYES = model(EntityRenderPipelineVariant.EYES);
    public static final RenderPipeline BANNER_PATTERN = model(EntityRenderPipelineVariant.BANNER_PATTERN);
    public static final RenderPipeline BREEZE_WIND = model(EntityRenderPipelineVariant.BREEZE_WIND);
    public static final RenderPipeline ENERGY_SWIRL = model(EntityRenderPipelineVariant.ENERGY_SWIRL);
    // The forward Z bias lives in RenderSetup now.
    public static final RenderPipeline ENTITY_SOLID_Z_OFFSET_FORWARD = ENTITY_SOLID;
    public static final RenderPipeline TEXT = glyph(TextRenderPipelineVariant.WORLD);
    public static final RenderPipeline TEXT_POLYGON_OFFSET = glyph(TextRenderPipelineVariant.WORLD_POLYGON_OFFSET);
    public static final RenderPipeline TEXT_GRAYSCALE = glyph(TextRenderPipelineVariant.WORLD_GRAYSCALE);
    public static final RenderPipeline TEXT_GRAYSCALE_POLYGON_OFFSET = glyph(TextRenderPipelineVariant.WORLD_GRAYSCALE_POLYGON_OFFSET);
    public static final RenderPipeline TEXT_SEE_THROUGH = glyph(TextRenderPipelineVariant.WORLD_SEE_THROUGH);
    public static final RenderPipeline TEXT_GRAYSCALE_SEE_THROUGH = glyph(TextRenderPipelineVariant.WORLD_GRAYSCALE_SEE_THROUGH);

    private static RenderPipeline model(EntityRenderPipelineVariant variant) {
        return entity(new EntityParameters(variant, null));
    }

    private static RenderPipeline glyph(TextRenderPipelineVariant variant) {
        return text(new TextParameters(variant, null));
    }
}
