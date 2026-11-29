"""Build the offline clipmap solid, horizon and water materials in Unreal Editor."""

from pathlib import Path
import sys

import unreal

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from create_terrain_materials import assets, custom_inputs, library, link, output, tools


PACKAGE = "/MinecraftVoxelClipmap/Materials"
SHADER = "/Plugin/MinecraftVoxelClipmap/Private/ClipmapSurface.ush"

# The commandlet starts before the editor's background Asset Registry scan.
unreal.AssetRegistryHelpers.get_asset_registry().scan_paths_synchronous([PACKAGE])


class Graph:
    def __init__(self, name, blend, shading):
        path = f"{PACKAGE}/{name}"
        self.material = assets.load_asset(path) if assets.does_asset_exist(path) else tools.create_asset(
            name, PACKAGE, unreal.Material, unreal.MaterialFactoryNew()
        )
        if not self.material:
            raise RuntimeError(f"Could not load or create {path}")
        for expression in library.get_material_expressions(self.material):
            library.delete_material_expression(self.material, expression)
        self.material.set_editor_properties(dict(shading_model=shading, blend_mode=blend))
        library.set_base_material_usage(self.material, unreal.MaterialUsage.MATUSAGE_STATIC_MESH, True)

    def node(self, kind, x, y, **properties):
        node = library.create_material_expression(self.material, getattr(unreal, f"MaterialExpression{kind}"), x, y)
        node.set_editor_properties(properties)
        return node

    def custom(self, label, code, channels, x, y, outputs=(), **sources):
        node = self.node("Custom", x, y, description=label, code=code, inputs=custom_inputs(*sources),
                         include_file_paths=[SHADER], output_type=getattr(
                             unreal.CustomMaterialOutputType, f"CMOT_FLOAT{channels}"))
        ports = []
        for name, size in outputs:
            port = unreal.CustomOutput()
            port.set_editor_properties(dict(output_name=name, output_type=getattr(
                unreal.CustomMaterialOutputType, f"CMOT_FLOAT{size}")))
            ports.append(port)
        if ports:
            node.set_editor_property("additional_outputs", ports)
        for name, source in sources.items():
            expression, port = source if isinstance(source, tuple) else (source, "")
            link(expression, node, name, port)
        return node

    def edge_coverage(self):
        high = self.node("VectorParameter", -790, 600, parameter_name="ClipmapCenterHigh",
                         default_value=unreal.LinearColor(0, 0, 0, 160000))
        low = self.node("VectorParameter", -790, 760, parameter_name="ClipmapCenterLow",
                        default_value=unreal.LinearColor(0, 0, 0, 204800))
        loaded = self.node("TextureObjectParameter", -790, 920, parameter_name="ClipmapLoadedChunks",
                           texture=unreal.load_asset("/Engine/EngineResources/DefaultTexture.DefaultTexture"))
        loaded_bounds = self.node("VectorParameter", -790, 1180, parameter_name="ClipmapLoadedBounds",
                                  default_value=unreal.LinearColor(0, 0, 0, 0))
        saved = self.node("TextureObjectParameter", -790, 1330, parameter_name="ClipmapSaveDistance",
                          texture=unreal.load_asset("/Engine/EngineResources/DefaultTexture.DefaultTexture"))
        saved_start = self.node("ScalarParameter", -790, 1490, parameter_name="ClipmapSaveEdgeStart",
                                default_value=-1.0)
        return self.custom("Layout, loaded Minecraft chunks and the save boundary", """
[branch] if (Overworld > 0.5)
{
    return ClipmapOverworldCoverage(Parameters, High, Low, Loaded, UseLoaded, Bounds, Saved, SavedSampler, SaveStart, Haze);
}
Haze = 0.0;
return ClipmapCoverage(Parameters, High, Low, Loaded, UseLoaded);
""", 1, -510, 630, outputs=(("Haze", 1),), High=(high, "RGBA"), Low=(low, "RGBA"), Loaded=loaded,
            UseLoaded=self.loaded_chunk_mode(), Bounds=(loaded_bounds, "RGBA"), Saved=saved, SaveStart=saved_start,
            Overworld=self.overworld_mode())

    def overworld_mode(self):
        if not hasattr(self, "overworld"):
            self.overworld = self.node("ScalarParameter", -790, 1590, parameter_name="ClipmapOverworld",
                                       default_value=0.0)
        return self.overworld

    def opacity_mask(self, coverage, legacy=False):
        sources = dict(Coverage=coverage)
        code = "return ClipmapDitherCoverage(Parameters, Coverage);"
        if legacy:
            dither = self.node("MaterialFunctionCall", -180, 620)
            dither.set_material_function(unreal.load_asset(
                "/Engine/Functions/Engine_MaterialFunctions02/Utility/DitherTemporalAA"))
            threshold = next(str(name) for name in library.get_material_expression_input_names(dither)
                             if str(name).startswith("Alpha Threshold"))
            link(coverage, dither, threshold)
            sources.update(Overworld=self.overworld_mode(), Dither=dither)
            code = """
[branch] if (Overworld > 0.5)
{
    return ClipmapDitherCoverage(Parameters, Coverage);
}
return Coverage >= 1.0 ? 1.0 : Coverage > 0.0 ? Dither : 0.0;
"""
        mask = self.custom("Temporal coverage", code, 1, 50, 600, **sources)
        output(mask, unreal.MaterialProperty.MP_OPACITY_MASK)

    def loaded_chunk_mode(self):
        if not hasattr(self, "live_join"):
            self.live_join = self.node("ScalarParameter", -790, 1080,
                                       parameter_name="ClipmapUseLoadedChunks", default_value=0.0)
        return self.live_join

    def save(self):
        library.recompile_material(self.material)
        if not assets.save_loaded_asset(self.material, False):
            raise RuntimeError(f"Could not save {self.material.get_path_name()}")
        unreal.log(f"MCUE_CLIPMAP_MATERIAL_SAVED {self.material.get_name()}")


def build_terrain(name, masked):
    graph = Graph(name, unreal.BlendMode.BLEND_MASKED if masked else unreal.BlendMode.BLEND_OPAQUE,
                  unreal.MaterialShadingModel.MSM_UNLIT)
    color = graph.node("VertexColor", -820, 0)
    light = graph.node("TextureCoordinate", -820, 100, coordinate_index=0)
    packed_material = graph.node("TextureCoordinate", -820, 180, coordinate_index=1)
    flags = graph.node("TextureCoordinate", -820, 260, coordinate_index=2)
    sky = graph.node("SkyAtmosphereDistantLightScatteredLuminance", -820, 360)
    sun = graph.node("SkyAtmosphereLightIlluminanceOnGround", -820, 430)
    light_direction = graph.node("SkyAtmosphereLightDirection", -820, 500)
    view = graph.node("CameraVectorWS", -820, 565)
    join = graph.loaded_chunk_mode()
    detail = graph.node("ScalarParameter", -820, 685, parameter_name="ClipmapSurfaceDetail", default_value=1.0)
    terrain = graph.custom("Voxel color and hemispheric ambient light", """
[branch] if (Overworld > 0.5)
{
    return ClipmapOverworldSolidRadiance(Parameters, Color.rgb, Light, PackedMaterial.x, Flags.x, Sky, Sun, LightDirection, View, Join, Detail);
}
return ClipmapSolidRadiance(Parameters, Color.rgb, Light, PackedMaterial.x, Flags.x, Sky, Sun, LightDirection, View, Join);
""", 3, -370, 0, Color=color, Light=light, PackedMaterial=packed_material, Flags=flags, Sky=sky, Sun=sun,
        LightDirection=light_direction, View=view, Join=join, Detail=detail, Overworld=graph.overworld_mode())
    output(terrain, unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    if masked:
        graph.opacity_mask(graph.edge_coverage(), legacy=True)
    graph.save()


def build_water(far):
    graph = Graph("M_ClipmapWaterFar" if far else "M_ClipmapWater",
                  unreal.BlendMode.BLEND_MASKED if far else unreal.BlendMode.BLEND_TRANSLUCENT,
                  unreal.MaterialShadingModel.MSM_UNLIT)
    if not far:
        graph.material.set_editor_properties(dict(
            translucency_pass=unreal.MaterialTranslucencyPass.MTP_BEFORE_DOF,
            compute_fog_per_pixel=True,
            use_translucency_vertex_fog=True,
        ))
    color = graph.node("VertexColor", -1100, 0)
    normal = graph.node("PixelNormalWS", -1100, 100)
    view = graph.node("CameraVectorWS", -1100, 200)
    coverage = graph.edge_coverage()
    haze = (coverage, "Haze")
    sources = dict(Normal=normal, View=view, Haze=haze)
    if far:
        reflection_code = "return ClipmapReflectedSkyDirection(Normal, View, Haze, Fresnel);"
    else:
        sources["Time"] = graph.node("Time", -1100, 300, override_period=True, period=128.0)
        reflection_code = "return ClipmapWaterReflection(Parameters, Normal, View, Time, Haze, Fresnel);"
    reflection = graph.custom("Reflected sky direction and water Fresnel", reflection_code,
                              3, -810, 160, outputs=(("Fresnel", 1),), **sources)
    sky = graph.node("SkyAtmosphereViewLuminance", -530, 100)
    link(reflection, sky, "WorldDirection")
    sources = dict(Color=color, Sky=sky, Fresnel=(reflection, "Fresnel"), Haze=haze)
    tint = "0.39"
    if not far:
        sources["Depth"] = graph.node("DepthFade", -530, 350, fade_distance_default=360.0)
        tint = "lerp(0.70, 0.39, Depth)"
    water = graph.custom("Water tint and reflected atmosphere", f"""
const float3 Tint = Color.rgb * {tint};
return lerp(Tint, max(Sky, 0.0), lerp(Fresnel, 0.85, Haze));
""", 3, -130, 20, **sources)
    output(water, unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    if far:
        graph.opacity_mask(coverage)
    else:
        opacity = graph.custom("Shallow translucency and horizon coverage",
                               "return Coverage * lerp(0.38, 0.995, smoothstep(0.0, 1.0, Depth));",
                               1, -130, 500, Coverage=coverage, Depth=sources["Depth"])
        output(opacity, unreal.MaterialProperty.MP_OPACITY)
    graph.save()


build_terrain("M_ClipmapTerrain", masked=False)
build_terrain("M_ClipmapTerrainEdge", masked=True)
build_water(far=False)
build_water(far=True)
