package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.VertexConsumer;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.SubmitNodeStorage;
import net.minecraft.client.renderer.feature.FeatureFrameContext;
import net.minecraft.client.renderer.feature.FeatureRendererMap;
import net.minecraft.client.renderer.feature.FeatureRendererType;
import net.minecraft.client.renderer.feature.TextFeatureRenderer;
import net.minecraft.client.renderer.feature.phase.FeatureRenderPhase;
import net.minecraft.client.renderer.feature.submit.SubmitNode;
import net.minecraft.client.renderer.rendertype.LayeringTransform;

import java.util.Collection;
import java.util.List;

final class McMesh {
    private boolean standaloneBackground;

    static void registerText(FeatureRendererMap features) {
        // Name tags are TextFeatureRenderer submits as of 26.3.
        features.put(TextFeatureRenderer.TYPE, new TextFeatureRenderer());
    }
    static void sort(SubmitNodeStorage submits, FeatureRenderPhase.Output output, boolean particles) {
        // OIT aliases the named phases to one collection. It must be visited only once.
        for (var ordered : submits.getSubmitsPerOrder().values()) {
            ordered.solid.sortInto(output);
            if (ordered.afterTerrain == ordered.oitTranslucent) {
                ordered.oitTranslucent.sortInto(output);
            } else {
                ordered.afterTerrain.sortInto(output);
                ordered.translucentBlocksAndItems.sortInto(output);
                ordered.translucentModels.sortInto(output);
                ordered.translucentCustomGeometry.sortInto(output);
                ordered.texts.sortInto(output);
                ordered.nameTags.sortInto(output);
            }
            if (particles) ordered.alwaysOnTopGizmos.sortInto(output);
        }
        // Unlike 26.2, all orders share this phase. Sorting it per order would duplicate vertices.
        if (particles) submits.seeThrough().sortInto(output);
    }
    void build(DynamicMeshCapture.FeatureBuilder builder, FeatureFrameContext context,
               FeatureRendererType<?> type, Collection<? extends SubmitNode> submits) {
        if (type != TextFeatureRenderer.TYPE) {
            builder.minecraftUe$buildDynamicGeometry(context, List.copyOf(submits));
            return;
        }
        // TextDisplay backgrounds now share the glyph pipeline. Do not merge their alpha draws with glyphs.
        for (var submit : submits) {
            standaloneBackground = ((TextFeatureRenderer.Submit) submit).content()
                    instanceof TextFeatureRenderer.Content.StandaloneBackground;
            try {
                builder.minecraftUe$buildDynamicGeometry(context, List.of(submit));
            } finally {
                standaloneBackground = false;
            }
        }
    }
    boolean textBackground(RenderPipeline pipeline) { return standaloneBackground; }
    VertexConsumer syntheticBackground(DynamicMeshCapture capture) {
        standaloneBackground = true;
        try {
            return capture.openSyntheticSink(RenderPipelines.TEXT, LayeringTransform.NO_LAYERING, true, false);
        } finally {
            standaloneBackground = false;
        }
    }
    static ColorTargetState colorTarget(RenderPipeline pipeline) {
        var targets = pipeline.getColorTargetStates();
        return targets.isEmpty() ? null : targets.getFirst();
    }
    static boolean sameShaders(RenderPipeline a, RenderPipeline b) { return a.getShaders().equals(b.getShaders()); }
}
