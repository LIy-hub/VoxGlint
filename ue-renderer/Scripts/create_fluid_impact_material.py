"""Build only /Game/Bridge/M_McFluidImpact with the UE Python commandlet.

Use -run=pythonscript -script=<this file> -AllowCommandletRendering -d3d12 -sm6.
The shared water builder also calls build() when regenerating all P3 effects.
"""

from pathlib import Path
import sys
import unreal

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))


def build(MaterialGraph, link):
    graph = MaterialGraph("M_McFluidImpact", unreal.MaterialShadingModel.MSM_DEFAULT_LIT,
                          unreal.BlendMode.BLEND_TRANSLUCENT, recreate=False)
    graph.material.set_editor_properties(dict(
        two_sided=True, tangent_space_normal=False, output_translucent_velocity=True,
        opacity_mask_clip_value=0.34, refraction_method=unreal.RefractionMode.RM_NONE,
        translucency_lighting_mode=unreal.TranslucencyLightingMode.TLM_SURFACE_PER_PIXEL_LIGHTING,
    ))
    include = ("/MinecraftUEViewer/Private/McFluidImpact.ush",)
    uv, vxy, vz_time, history = [
        graph.node("TextureCoordinate", -1070, 120 * i, coordinate_index=i) for i in range(4)
    ]
    color = graph.node("VertexColor", -1070, 490)
    prev = graph.node("PreviousFrameSwitch", -740, 730)
    link(graph.scalar(0, -1070, 730), prev, "Current Frame")
    link(graph.scalar(1, -1070, 835), prev, "Previous Frame")
    offset = graph.custom("Release arc and previous deformation", """
        return McImpactOffset(Vxy, VzTime, History, Corner.rgb, Previous);
    """, 3, -310, 650, include_paths=include, Vxy=vxy, VzTime=vz_time, History=history,
        Corner=color, Previous=prev)
    eye = graph.custom("Relative view in centimeters", """
        #if PIXELSHADER
        return ResolvedView.TranslatedWorldCameraOrigin - GetTranslatedWorldPosition(Parameters);
        #else
        return float3(0,0,1);
        #endif
    """, 3, -810, -360)
    # The velocity pass writes depth. Keep collision/clearance in the motion
    # model and silhouette filtering in UV space, without sampling SceneDepth.
    normal = graph.custom("Rolled rim, stretched droplet and bubble normals", """
        return McImpactNormal(UV, History.y, ToEye, Corner.rgb, Vxy, VzTime);
    """, 3, -410, 180, include_paths=include, UV=uv, History=history, ToEye=eye,
        Corner=color, Vxy=vxy, VzTime=vz_time)
    rgba = graph.custom("Draining water film, aerated fans and entrained bubbles", """
        return McImpactFilmColor(UV, History, Alpha, ToEye, FilmNormal);
    """, 4, -220, -320, include_paths=include, UV=uv, History=history, Alpha=(color, "A"),
        ToEye=eye, FilmNormal=normal)
    roughness = graph.custom("Microfacet roughness", """
        return McImpactRoughness(UV, History.y);
    """, 1, -290, 350, include_paths=include, UV=uv, History=history)
    graph.output(offset, "WORLD_POSITION_OFFSET")
    graph.output(graph.custom("Two-sided foam lighting", """
        return McImpactLitNormal(FilmNormal, History.y);
    """, 3, -130, 180, include_paths=include, FilmNormal=normal, History=history), "NORMAL")
    graph.output(graph.mask(rgba, "rgb", -160, -330), "BASE_COLOR")
    graph.output(graph.mask(rgba, "a", -160, -120), "OPACITY")
    graph.output(roughness, "ROUGHNESS")
    graph.output(graph.custom("Water F0 and diffuse mist", """
        return History.y > 3.5 && History.y < 5.5 ? 0.0 : 0.255;
    """, 1, -240, 500, History=history), "SPECULAR")
    graph.save(check_compile=True)


if __name__ == "__main__":
    from create_mc_materials import MaterialGraph, link
    build(MaterialGraph, link)
