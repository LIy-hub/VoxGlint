package dev.minecraftue.bridge;

import com.mojang.blaze3d.pipeline.ColorTargetState;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.vertex.VertexConsumer;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.SubmitNodeStorage;
import net.minecraft.client.renderer.feature.FeatureFrameContext;
import net.minecraft.client.renderer.feature.FeatureRendererMap;
import net.minecraft.client.renderer.feature.FeatureRendererType;
import net.minecraft.client.renderer.feature.NameTagFeatureRenderer;
import net.minecraft.client.renderer.feature.TextFeatureRenderer;
import net.minecraft.client.renderer.feature.phase.FeatureRenderPhase;
import net.minecraft.client.renderer.feature.submit.SubmitNode;
import net.minecraft.client.renderer.rendertype.LayeringTransform;

import java.util.Collection;
import java.util.List;

final class McMesh {
    static void registerText(FeatureRendererMap features) {
        features.put(TextFeatureRenderer.TYPE, new TextFeatureRenderer());
        features.put(NameTagFeatureRenderer.TYPE, new NameTagFeatureRenderer());
    }
    static void sort(SubmitNodeStorage submits, FeatureRenderPhase.Output output, boolean particles) {
        for (var ordered : submits.getSubmitsPerOrder().values()) {
            ordered.solid.sortInto(output);
            ordered.afterTerrain.sortInto(output);
            ordered.translucentBlocksAndItems.sortInto(output);
            ordered.translucentModels.sortInto(output);
            ordered.translucentCustomGeometry.sortInto(output);
            ordered.texts.sortInto(output);
            ordered.nameTags.sortInto(output);
            if (particles) {
                ordered.seeThroughNameTags.sortInto(output);
                ordered.alwaysOnTop.sortInto(output);
            }
        }
    }
    void build(DynamicMeshCapture.FeatureBuilder builder, FeatureFrameContext context,
               FeatureRendererType<?> type, Collection<? extends SubmitNode> submits) {
        builder.minecraftUe$buildDynamicGeometry(context, List.copyOf(submits));
    }
    boolean textBackground(RenderPipeline pipeline) {
        return pipeline == RenderPipelines.TEXT_BACKGROUND || pipeline == RenderPipelines.TEXT_BACKGROUND_SEE_THROUGH;
    }
    VertexConsumer syntheticBackground(DynamicMeshCapture capture) {
        return capture.openSyntheticSink(RenderPipelines.TEXT_BACKGROUND, LayeringTransform.NO_LAYERING, true, false);
    }
    static ColorTargetState colorTarget(RenderPipeline pipeline) { return pipeline.getColorTargetState(); }
    static boolean sameShaders(RenderPipeline a, RenderPipeline b) {
        return a.getVertexShader().equals(b.getVertexShader()) && a.getFragmentShader().equals(b.getFragmentShader());
    }
}
