"""Build the End shell parameter collection, terrain material and HDR lens."""

import math
from pathlib import Path
import sys

import unreal

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from create_terrain_materials import assets, custom_inputs, library, link, output, tools


PACKAGE = "/Game/Bridge"
SHADERS = "/MinecraftUEViewer/Private"


def load_or_create(name, cls, factory):
    path = f"{PACKAGE}/{name}"
    asset = assets.load_asset(path) if assets.does_asset_exist(path) else tools.create_asset(
        name, PACKAGE, cls, factory()
    )
    if not asset:
        raise RuntimeError(f"Could not create {path}")
    return asset


def save(asset):
    if not assets.save_loaded_asset(asset, False):
        raise RuntimeError(f"Could not save {asset.get_path_name()}")


collection = load_or_create("MPC_McEndShell", unreal.MaterialParameterCollection,
                            unreal.MaterialParameterCollectionFactoryNew)
old_parameters = list(collection.get_editor_property("vector_parameters"))
parameters = [entry for entry in old_parameters if str(entry.get_editor_property("parameter_name")) != "EndShellFarChart"]
existing = {str(entry.get_editor_property("parameter_name")): entry for entry in parameters}
collection_changed = len(parameters) != len(old_parameters)
default_polar_limit = math.acos(1.0 - 2.0 * 0.4)
for name, value in (
    ("EndShellCenterHigh", (0, 0, 306000, 0)),
    ("EndShellCenterLow", (0, 0, 0, 0)),
    ("EndShellPrevCenterHigh", (0, 0, 306000, 0)),
    ("EndShellPrevCenterLow", (0, 0, 0, 0)),
    ("EndShellShape", (300000, 12000, 72000, default_polar_limit)),
    ("EndShellPrevShape", (300000, 12000, 72000, default_polar_limit)),
    ("EndLensOptics", (5200, 0, 72000, 0)),
    ("EndLensDiskNormal", (-0.38, -0.90, 0.22, 0)),
    ("EndSupernovaEnvelope", (0, 0, 0, 0)),
    ("EndSupernovaDynamics", (0, 0, 0, 0)),
    ("EndSupernovaScale", (0, 0, 0, 0)),
):
    parameter = existing.get(name)
    default = unreal.LinearColor(*value)
    if parameter is None:
        parameter = unreal.CollectionVectorParameter()
        parameter.set_editor_properties(dict(parameter_name=name, default_value=default))
        parameters.append(parameter)
        collection_changed = True
    elif parameter.get_editor_property("default_value") != default:
        parameter.set_editor_property("default_value", default)
        collection_changed = True
if collection_changed:
    collection.set_editor_property("vector_parameters", parameters)
    save(collection)


class Graph:
    def __init__(self, name, shader):
        self.material = load_or_create(name, unreal.Material, unreal.MaterialFactoryNew)
        self.shader = f"{SHADERS}/{shader}.ush"
        library.delete_all_material_expressions(self.material)

    def node(self, kind, x, y, **properties):
        expression = library.create_material_expression(
            self.material, getattr(unreal, f"MaterialExpression{kind}"), x, y
        )
        for key, value in properties.items():
            expression.set_editor_property(key, value)
        return expression

    def custom(self, name, code, channels, x, y, outputs=(), **inputs):
        expression = self.node("Custom", x, y, description=name, code=code, inputs=custom_inputs(*inputs),
                               include_file_paths=[self.shader], output_type=getattr(
                                   unreal.CustomMaterialOutputType, f"CMOT_FLOAT{channels}"))
        ports = []
        for label, size in outputs:
            port = unreal.CustomOutput()
            port.set_editor_properties(dict(output_name=label, output_type=getattr(
                unreal.CustomMaterialOutputType, f"CMOT_FLOAT{size}")))
            ports.append(port)
        if ports:
            expression.set_editor_property("additional_outputs", ports)
        for key, source in inputs.items():
            if isinstance(source, tuple):
                link(source[0], expression, key, source[1])
            else:
                link(source, expression, key)
        return expression

    def parameter(self, name, x, y):
        return self.node("CollectionParameter", x, y, collection=collection, parameter_name=name)

    def vector(self, name, value, x, y):
        return self.node("VectorParameter", x, y, parameter_name=name, default_value=unreal.LinearColor(*value))

    def interpolate(self, source, x, y):
        interpolator = self.node("VertexInterpolator", x, y)
        link(source, interpolator)
        return interpolator

    def save(self):
        errors = library.recompile_material(self.material)
        if errors:
            raise RuntimeError("\n".join(errors))
        save(self.material)
        unreal.log(f"MCUE_END_MATERIAL_SAVED {self.material.get_name()}")


def build_lod():
    graph = Graph("M_McEndLod", "McEndLod")
    graph.material.set_editor_properties(dict(blend_mode=unreal.BlendMode.BLEND_MASKED,
        shading_model=unreal.MaterialShadingModel.MSM_DEFAULT_LIT, opacity_mask_clip_value=0.5,
        tangent_space_normal=False))

    uv, source, face, source_column = [graph.node("TextureCoordinate", -1100, 150 * i, coordinate_index=i)
                                       for i in range(4)]
    packed = graph.node("VertexColor", -1100, 600)
    vertex_normal = graph.node("VertexNormalWS", -1100, 750)
    view_direction = graph.node("CameraVectorWS", -1100, 900)
    center = dict(CenterHigh=graph.parameter("EndShellCenterHigh", -1400, 0),
                  CenterLow=graph.parameter("EndShellCenterLow", -1400, 150))
    shape = graph.parameter("EndShellShape", -1400, 600)
    supernova_envelope = graph.parameter("EndSupernovaEnvelope", -1400, 1180)
    supernova_dynamics = graph.parameter("EndSupernovaDynamics", -1400, 1320)
    supernova_scale = graph.parameter("EndSupernovaScale", -1400, 1460)
    # Live range in cm, fade end and start in radians, and the rim darkening toggle.
    clip = graph.vector("EndLodClip", (19200, default_polar_limit, 0.72 * default_polar_limit, 1), -1100, 1050)
    disk = graph.vector("EndLodDiskNormal", (-0.38, -0.90, 0.22, 52), -1100, 1200)
    key = graph.vector("EndLodKey", (0, 0, 1, 28), -1100, 1350)
    key_color = graph.vector("EndLodKeyColor", (1.38, 0.86, 0.36, 1), -1100, 1500)
    probe = graph.node("ScalarParameter", -1100, 1650, parameter_name="EndLodCoverageProbe", default_value=0.0)
    live_mask = graph.node("TextureObjectParameter", -1400, 890, parameter_name="EndLodLiveMask",
                           texture=unreal.load_asset("/Engine/EngineResources/WhiteSquareTexture"))
    live_bounds = graph.vector("EndLodLiveMaskBounds", (0, 0, -1, -1), -1400, 1030)

    offset = graph.custom("Per-vertex sphere offset", """
#if VERTEXSHADER
return McEndShellWpo(Parameters, CenterHigh.rgb, CenterLow.rgb, Shape);
#else
return 0.0.xxx;
#endif
""", 3, -620, -500, Shape=shape, **center)
    output(offset, unreal.MaterialProperty.MP_WORLD_POSITION_OFFSET)

    live = graph.custom("Live column visibility and distance at each source vertex", """
#if VERTEXSHADER
return McEndLiveFrontier(Parameters, ColumnOffset, Frontier.x, LiveMask, Bounds);
#else
return float3(Frontier.x, 64.0, 1.0);
#endif
""", 3, -620, 620, ColumnOffset=source_column, Frontier=uv, LiveMask=live_mask, Bounds=(live_bounds, "RGBA"))
    live_inputs = graph.interpolate(live, -570, 730)

    bent_vertex = graph.custom("Vertex normal rotated about the horizontal tangent", """
#if VERTEXSHADER
return McEndRotateNormal(Parameters, VertexNormal, CenterHigh.rgb, CenterLow.rgb, Shape);
#else
return VertexNormal;
#endif
""", 3, -620, -60, VertexNormal=vertex_normal, Shape=shape, **center)
    bent_normal = graph.custom("World-space normal on the shell", """
#if RAYHITGROUPSHADER
return normalize(Parameters.TangentToWorld[2]);
#else
return normalize(BentNormal);
#endif
""", 3, -80, 50, BentNormal=graph.interpolate(bent_vertex, -350, 50))
    output(bent_normal, unreal.MaterialProperty.MP_NORMAL)

    local_xy = graph.custom("Source position before sphere deformation", """
#if VERTEXSHADER
return GetPositionPrimitiveSpace(Parameters).xy;
#else
return 0.0.xx;
#endif
""", 2, -640, 220)

    fade = graph.custom("Polar cap fade and End island occlusion", """
FPrimitiveSceneData primitive = GetPrimitiveData(Parameters);
float4 tileHigh = primitive.CustomPrimitiveData[0];
FDFVector3 player = McEndPlayerPosition(CenterHigh.rgb, CenterLow.rgb, Shape.x);
#if RAYHITGROUPSHADER
float2 local = GetPositionPrimitiveSpace(Parameters).xy;
float3 shellCell = floor(float3(Source, Frontier.y) * 0.5);
RayThreshold = McEndBlockHash(shellCell, 512.0);
#else
float2 local = LocalXY;
RayThreshold = 0.0;
#endif
float d = length(McEndTileRelative(float3(local, 0.0), tileHigh, primitive.CustomPrimitiveData[1].xyz, player).xy);
float theta = McEndArcDistance(d, Shape) / Shape.x;
Theta = theta;
EdgeFade = 1.0 - smoothstep(Clip.z, Clip.y, theta);
float3 world = DFDemote(DFSubtract(WSToDF(GetWorldPosition(Parameters)), MakeDFVector3(CenterHigh.rgb, CenterLow.rgb)));
float3 view = GetTranslatedWorldPosition(Parameters) - ResolvedView.TranslatedWorldCameraOrigin;
LiveDistance = min(d - max(Clip.x, Shape.y), length(world.xy) - Clip.x) * 0.01;
float frontier = min(FrontierLive.x, LiveDistance * 0.65);
return FrontierLive.z > 0.5 ? McEndLodMask(frontier, float3(Source, Frontier.y), world, view, DiskNormal) : 0.0;
""", 1, -350, 390, outputs=(("LiveDistance", 1), ("EdgeFade", 1), ("RayThreshold", 1), ("Theta", 1)),
        Source=source, Frontier=uv, FrontierLive=live_inputs, LocalXY=graph.interpolate(local_xy, -570, 310),
        Shape=shape, Clip=(clip, "RGBA"), DiskNormal=(disk, "RGBA"), **center)

    function = unreal.load_asset("/Engine/Functions/Engine_MaterialFunctions02/Utility/DitherTemporalAA")
    dither = graph.node("MaterialFunctionCall", -60, 390)
    dither.set_material_function(function)
    alpha = next(name for name in library.get_material_expression_input_names(dither) if str(name).startswith("Alpha Threshold"))
    link(fade, dither, str(alpha), "EdgeFade")
    opacity = graph.custom("Temporal silhouette with stable ray coverage", """
#if RAYHITGROUPSHADER
    float visible = EdgeFade > 0.0 && EdgeFade >= RayThreshold;
#else
    float visible = EdgeFade > 0.0 ? step(0.5, TemporalDither) : 0.0;
#endif
    return Coverage * visible;
""", 1, 160, 390, Coverage=fade, TemporalDither=dither, EdgeFade=(fade, "EdgeFade"),
        RayThreshold=(fade, "RayThreshold"))
    output(opacity, unreal.MaterialProperty.MP_OPACITY_MASK)

    pbr = graph.custom("Voxel shading and light from the sphere center", """
float seamDistance = min(FrontierLive.y, LiveDistance);
float3 world = DFDemote(DFSubtract(WSToDF(GetWorldPosition(Parameters)), MakeDFVector3(CenterHigh.rgb, CenterLow.rgb)));
float3 view = GetTranslatedWorldPosition(Parameters) - ResolvedView.TranslatedWorldCameraOrigin;
float3 albedo = McEndLodSurface(float3(Source, Frontier.y), Face, float4(Packed, Tone), seamDistance, world, view,
    Normal, TowardEye, Key, KeyColor, Rough, Spec, Occlusion, Radiance);
if (CoverageProbe > 0.5) { Spec = 0.0; Radiance = float3(0.0, 6.0, 0.0); return float3(0.0, 0.0, 0.0); }
float rimTone = RimDarkening > 0.5 ? pow(saturate(EdgeFade), 1.5) : 1.0;
Spec *= rimTone;
Radiance *= rimTone;
Radiance += McEndLodSupernovaSweep(Theta, world, Normal, TowardEye, albedo, Occlusion, EdgeFade,
    SupernovaEnvelope, SupernovaDynamics, SupernovaScale);
return albedo * rimTone;
""", 3, -80, 680, outputs=(("Rough", 1), ("Spec", 1), ("Occlusion", 1), ("Radiance", 3)),
        Source=source, Frontier=uv, Face=face, Packed=packed, Tone=(packed, "A"), FrontierLive=live_inputs,
        LiveDistance=(fade, "LiveDistance"), EdgeFade=(fade, "EdgeFade"), Theta=(fade, "Theta"),
        Normal=bent_normal, TowardEye=view_direction,
        Key=(key, "RGBA"), KeyColor=key_color, CoverageProbe=probe, RimDarkening=(clip, "A"),
        SupernovaEnvelope=supernova_envelope, SupernovaDynamics=supernova_dynamics, SupernovaScale=supernova_scale,
        **center)
    output(pbr, unreal.MaterialProperty.MP_BASE_COLOR)
    for port, target in (("Rough", "ROUGHNESS"), ("Spec", "SPECULAR"), ("Occlusion", "AMBIENT_OCCLUSION"),
                         ("Radiance", "EMISSIVE_COLOR")):
        if not library.connect_material_property(pbr, port, getattr(unreal.MaterialProperty, f"MP_{target}")):
            raise RuntimeError(f"Could not connect {port} to {target}")
    graph.save()


def build_lens():
    graph = Graph("M_McEndLens", "McEndLens")
    graph.material.set_editor_properties(dict(material_domain=unreal.MaterialDomain.MD_POST_PROCESS,
        # UE 5.8 name for the legacy Before Tonemapping injection point.
        blendable_location=unreal.BlendableLocation.BL_SCENE_COLOR_AFTER_DOF))
    scene = graph.node("SceneTexture", -680, 0, scene_texture_id=unreal.SceneTextureId.PPI_POST_PROCESS_INPUT0)
    depth = graph.node("SceneTexture", -680, 190, scene_texture_id=unreal.SceneTextureId.PPI_SCENE_DEPTH)
    lens = graph.custom("Project the shared sphere center and lens the HDR scene", """
#if POST_PROCESS_MATERIAL && SHADING_PATH_DEFERRED
return McEndLensColor(GetViewportUV(Parameters), Color.rgb, Depth.r, CenterHigh.rgb, CenterLow.rgb, Optics, DiskNormal.rgb);
#else
return Color.rgb;
#endif
""", 3, -220, 70, Color=(scene, "Color"), Depth=(depth, "Color"),
        CenterHigh=graph.parameter("EndShellCenterHigh", -680, 370),
        CenterLow=graph.parameter("EndShellCenterLow", -680, 500),
        Optics=graph.parameter("EndLensOptics", -680, 630),
        DiskNormal=graph.parameter("EndLensDiskNormal", -680, 760))
    output(lens, unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    graph.save()


if __name__ == "__main__":
    build_lens()
    build_lod()
