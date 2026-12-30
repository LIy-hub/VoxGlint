"""Build the offline clipmap solid, horizon and water materials in Unreal Editor."""

from pathlib import Path
import sys

import unreal

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from create_terrain_materials import assets, custom_inputs, library, link, output, tools


PACKAGE = "/MinecraftVoxelClipmap/Materials"
ARRAY_FALLBACK = f"{PACKAGE}/T_ClipmapArrayFallback"
SHADER = "/Plugin/MinecraftVoxelClipmap/Private/ClipmapSurface.ush"
WATER_P1 = "/MinecraftUEViewer/Private/McWaterP1.ush"
WATER_BOUNDARY_TINT = "/MinecraftUEViewer/Private/McWaterBoundaryTint.ush"
WATER_REFLECTION = "/MinecraftUEViewer/Private/McWaterP3.ush"
WATERBED_SHADER = "/Plugin/MinecraftVoxelClipmap/Private/ClipmapWaterbed.ush"
VOXY_SHADER = "/Plugin/MinecraftVoxelClipmap/Private/ClipmapVoxyProjection.ush"

# The commandlet starts before the editor's background Asset Registry scan.
unreal.AssetRegistryHelpers.get_asset_registry().scan_paths_synchronous([PACKAGE])


def ensure_array_fallback():
    if assets.does_asset_exist(ARRAY_FALLBACK):
        fallback = assets.load_asset(ARRAY_FALLBACK)
        if fallback:
            return fallback
    factory = unreal.Texture2DArrayFactory()
    fallback = tools.create_asset("T_ClipmapArrayFallback", PACKAGE, unreal.Texture2DArray, factory)
    if not fallback:
        raise RuntimeError(f"Could not create {ARRAY_FALLBACK}")
    fallback.set_editor_property("source_textures", [unreal.load_asset("/Engine/EngineResources/Black")])
    fallback.set_editor_property("srgb", False)
    if not assets.save_loaded_asset(fallback, False):
        raise RuntimeError(f"Could not save {ARRAY_FALLBACK}")
    unreal.log(f"MCUE_CLIPMAP_MATERIAL_SAVED {fallback.get_name()}")
    return fallback


class Graph:
    def __init__(self, name, blend, shading):
        path = f"{PACKAGE}/{name}"
        self.material = assets.load_asset(path) if assets.does_asset_exist(path) else tools.create_asset(
            name, PACKAGE, unreal.Material, unreal.MaterialFactoryNew()
        )
        if not self.material:
            raise RuntimeError(f"Could not load or create {path}")
        count = library.get_num_material_expressions(self.material)
        while count:
            library.delete_all_material_expressions(self.material)
            remaining = library.get_num_material_expressions(self.material)
            if remaining >= count:
                raise RuntimeError(f"Could not remove stale expressions from {path}")
            count = remaining
        # Set blend_mode before shading_model so SingleLayerWater accepts BLEND_MASKED cleanly
        # when migrating an existing BLEND_TRANSLUCENT material asset.
        self.material.set_editor_property("blend_mode", blend)
        self.material.set_editor_property("shading_model", shading)
        self.material.set_editor_property("use_material_attributes", False)
        self.material.set_editor_property("two_sided", False)
        self.material.set_editor_property("opacity_mask_clip_value", 0.5)
        library.set_base_material_usage(self.material, unreal.MaterialUsage.MATUSAGE_STATIC_MESH, True)

    def node(self, kind, x, y, **properties):
        node = library.create_material_expression(self.material, getattr(unreal, f"MaterialExpression{kind}"), x, y)
        node.set_editor_properties(properties)
        return node

    def mask(self, source, channels, x, y):
        expr = self.node("ComponentMask", x, y, **{channel: channel in channels for channel in "rgba"})
        link(source, expr)
        return expr

    def custom(self, label, code, channels, x, y, outputs=(), includes=(), **sources):
        node = self.node("Custom", x, y, description=label, code=code, inputs=custom_inputs(*sources),
                         include_file_paths=[SHADER, *includes], output_type=getattr(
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

    def center_high(self):
        if not hasattr(self, "_center_high"):
            self._center_high = self.node("VectorParameter", -790, 600, parameter_name="ClipmapCenterHigh",
                                          default_value=unreal.LinearColor(0, 0, 0, 160000))
        return self._center_high

    def center_low(self):
        if not hasattr(self, "_center_low"):
            self._center_low = self.node("VectorParameter", -790, 760, parameter_name="ClipmapCenterLow",
                                         default_value=unreal.LinearColor(0, 0, 0, 204800))
        return self._center_low

    def edge_coverage(self):
        high = self.center_high()
        low = self.center_low()
        loaded = self.node("TextureObjectParameter", -790, 920, parameter_name="ClipmapLoadedChunks",
                           texture=unreal.load_asset("/Engine/EngineResources/DefaultTexture.DefaultTexture"))
        loaded_bounds = self.node("VectorParameter", -790, 1180, parameter_name="ClipmapLoadedBounds",
                                  default_value=unreal.LinearColor(0, 0, 0, 0))
        saved = self.node("TextureObjectParameter", -790, 1330, parameter_name="ClipmapSaveDistance",
                          texture=unreal.load_asset("/Engine/EngineResources/DefaultTexture.DefaultTexture"))
        saved_start = self.node("ScalarParameter", -790, 1490, parameter_name="ClipmapSaveEdgeStart",
                                default_value=-1.0)
        min_y = self.node("ScalarParameter", -790, 1690, parameter_name="ClipmapMinY", default_value=-64.0)
        return self.custom("Layout, loaded Minecraft sections and the save boundary", """
return ClipmapOverworldCoverage(Parameters, High, Low, Loaded, UseLoaded, Bounds, Saved, SavedSampler, SaveStart, MinY, Haze);
""", 1, -510, 630, outputs=(("Haze", 1),), High=(high, "RGBA"), Low=(low, "RGBA"), Loaded=loaded,
            UseLoaded=self.loaded_chunk_mode(), Bounds=(loaded_bounds, "RGBA"), Saved=saved, SaveStart=saved_start,
            MinY=min_y)

    def overworld_mode(self):
        if not hasattr(self, "overworld"):
            self.overworld = self.node("ScalarParameter", -790, 1590, parameter_name="ClipmapOverworld",
                                       default_value=0.0)
        return self.overworld

    def sun_field(self):
        def vector(name, y):
            value = self.node("VectorParameter", -1760, y, parameter_name=name,
                              default_value=unreal.LinearColor(0, 0, 0, 0))
            return (value, "RGBA")

        return dict(Heights=self.node("TextureObjectParameter", -1760, 400,
                                      parameter_name="ClipmapSunHeights",
                                      texture=unreal.load_asset("/Engine/EngineResources/Black"),
                                      sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR),
                    SunGridHigh=vector("ClipmapSunGridHigh", 580), SunGridLow=vector("ClipmapSunGridLow", 760))

    def opacity_mask(self, coverage, legacy=False, attributes=None):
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
        if attributes:
            link(mask, attributes, "OpacityMask")
        else:
            output(mask, unreal.MaterialProperty.MP_OPACITY_MASK)

    def loaded_chunk_mode(self):
        if not hasattr(self, "live_join"):
            self.live_join = self.node("ScalarParameter", -790, 1080,
                                       parameter_name="ClipmapUseLoadedChunks", default_value=0.0)
        return self.live_join

    def save(self):
        errors = library.recompile_material(self.material)
        if errors:
            raise RuntimeError(f"{self.material.get_name()} failed to compile:\n" + "\n".join(errors))
        if not assets.save_loaded_asset(self.material, False):
            raise RuntimeError(f"Could not save {self.material.get_path_name()}")
        unreal.log(f"MCUE_CLIPMAP_MATERIAL_SAVED {self.material.get_name()}")


def waterbed_material(graph, color, light, roughness, block_light, face_uv, tex_meta, keep_color=False):
    def scalar(name, default, y):
        return graph.node("ScalarParameter", -1520, y, parameter_name=name, default_value=default)

    def vector(name, default, y):
        return graph.node("VectorParameter", -1520, y, parameter_name=name, default_value=unreal.LinearColor(*default))

    def texture(name, path, y, sampler=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR):
        return graph.node("TextureObjectParameter", -1520, y, parameter_name=name, texture=unreal.load_asset(path),
                          sampler_type=sampler)

    channel = graph.node("TextureCoordinate", -1520, -510, coordinate_index=6)
    receiver = graph.custom("Exposed block-scale solid facing water", "return Channel.x * Enabled;", 1, -1120, -540,
                            Channel=channel, Enabled=scalar("ClipmapWaterbedLighting", 0.0, -620))
    collection = unreal.load_asset("/Game/Bridge/MPC_McLightingLod")
    if not collection:
        raise RuntimeError("Missing the shared Minecraft terrain lighting collection")
    uniforms = {}
    for index, semantic in enumerate(("EyeHigh", "EyeLow", "Settings", "CacheMin", "CacheWrap", "Peaks")):
        uniform = graph.node("CollectionParameter", -1520, -2750 - 130 * index,
                             collection=collection, parameter_name="LightingLod" + semantic)
        uniforms[semantic] = uniform

    gray = "/Engine/EngineResources/Gray"
    source_rects = texture("ClipmapRing0SourceRects", gray, -780)
    albedo_atlas = texture("VoxelAtlas", "/Engine/EngineResources/WhiteSquareTexture", -1080,
                           unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    atlas_size = (vector("AtlasDimensions", (16, 16, 0, 0), -1620), "RGBA")
    sky_occlusion = scalar("OverworldSkyOcclusion", 0.0, -2410)
    rect = graph.custom("Original terrain sprite rectangle", """
return ClipmapWaterbedRect(Receiver, UseRects, TexMeta.x, SourceRects, AlbedoAtlas, AtlasSize.xy);
""", 4, -1150, -780, includes=(WATERBED_SHADER,), Receiver=receiver, TexMeta=tex_meta, SourceRects=source_rects,
        AlbedoAtlas=albedo_atlas, UseRects=scalar("ClipmapUseSourceRects", 0.0, -920), AtlasSize=atlas_size)
    sample = dict(FaceUV=face_uv, Rect=rect, AtlasSize=atlas_size, Filter=scalar("TerrainFilter", 0.0, -1790))
    # Each GBuffer property is a value, independent of the order in which the base pass compiles attributes.
    base = graph.custom("Terrain color for the submerged receiver", """
const float4 Gradients = ClipmapWaterbedDerivatives(FaceUV);
[branch] if (Receiver < 0.5) return 0.0;
return ClipmapWaterbedBase(Color.rgb, Light.x, FaceUV, Gradients, TexMeta.y, KEEP_COLOR, Rect,
    SourceRects, Atlas, AtlasSampler, AtlasSize.xy, Filter);
""".replace("KEEP_COLOR", "true" if keep_color else "false"), 3, -825, -800, includes=(WATERBED_SHADER,),
        Receiver=receiver, Color=color, Light=light, TexMeta=tex_meta, SourceRects=source_rects, Atlas=albedo_atlas,
        **sample)
    normal = graph.custom("Terrain normal for the submerged receiver", """
const float4 Gradients = ClipmapWaterbedDerivatives(FaceUV);
const float4 Encoded = ClipmapWaterbedAttributes(Atlas, AtlasSampler, FaceUV, Gradients, Rect, AtlasSize.xy,
    Filter, float4(128.0 / 255.0, 128.0 / 255.0, 1.0, 1.0));
return McTerrainLabNormal(Encoded);
""", 3, -825, -1030, includes=(WATERBED_SHADER,), Atlas=texture("NormalAtlas", gray, -1260), **sample)
    packed = graph.custom("LabPBR terrain texture for the submerged receiver", """
const float4 Gradients = ClipmapWaterbedDerivatives(FaceUV);
return ClipmapWaterbedAttributes(Atlas, AtlasSampler, FaceUV, Gradients, Rect, AtlasSize.xy,
    Filter, float4(Roughness.x * Roughness.x, 0.0, 0.0, 1.0));
""", 4, -825, -1260, includes=(WATERBED_SHADER,), Roughness=roughness, Atlas=texture("PbrAtlas", gray, -1430),
        **sample)
    surface = graph.custom("Submerged roughness, metalness and occlusion", """
if (Receiver < 0.5) return float3(1.0, 0.0, 1.0);
return ClipmapWaterbedResponse(Packed, Light, BlockLight.x, SkyOcclusion);
""", 3, -525, -1070, includes=(WATERBED_SHADER,), Receiver=receiver, Packed=packed, Light=light,
        BlockLight=block_light, SkyOcclusion=sky_occlusion)
    emission = graph.custom("Shared ambient and block light for the submerged receiver", """
return ClipmapWaterbedEmission(Parameters, Receiver, Base, Packed, Light, BlockLight.x, LightCache, LightCacheSampler,
    EyeHigh.xyz, EyeLow.xyz, Settings, CacheMin, CacheWrap, Peaks, FallbackBlock, FallbackSky, AmbientFloor,
    SkyOcclusion, EmissiveBase, EmissiveDayBoost);
""", 3, -525, -1390, includes=(WATERBED_SHADER,), Receiver=receiver, Base=base, Packed=packed, Light=light,
        BlockLight=block_light,
        LightCache=texture("LightingLodVolume", "/Engine/EngineResources/DefaultVolumeTexture", -1890),
        FallbackBlock=scalar("FallbackBlockFill", 0.0, -2030),
        FallbackSky=(vector("FallbackSkyFill", (0, 0, 0, 0), -2150), "RGB"),
        AmbientFloor=(vector("AmbientFloor", (0, 0, 0, 0), -2280), "RGB"),
        SkyOcclusion=sky_occlusion,
        EmissiveBase=scalar("EmissiveBase", 48.0, -2510), EmissiveDayBoost=scalar("EmissiveDayBoost", 0.0, -2620),
        **uniforms)
    return dict(receiver=receiver, base=base, normal=normal, surface=surface, emission=emission)


def waterbed_outputs(graph, bed, radiance):
    # UE 5.8 marks any shading-model set containing Unlit as unlit and drops its lit inputs.
    # A fixed ClearCoat shader carries wet PBR and the dry deferred-to-distant transition.
    attributes = graph.node("MakeMaterialAttributes", 100, -390)
    surface = graph.custom("Waterbed and live dry diffuse receivers",
                           "return Bed + Dry;", 3, -140, -760, Bed=bed["base"], Dry=(radiance, "LiveBase"))
    link(surface, attributes, "BaseColor")
    link(bed["normal"], attributes, "Normal")
    for index, (channel, name) in enumerate((("r", "Roughness"), ("g", "Metallic"), ("b", "AmbientOcclusion"))):
        link(graph.mask(bed["surface"], channel, -240, -390 - 55 * index), attributes, name)
    specular = graph.custom("Submerged terrain specular", "return Receiver * 0.5;", 1, -240, -585,
                            Receiver=bed["receiver"])
    link(specular, attributes, "Specular")
    link(graph.node("Constant", -240, -680, r=0.0), attributes, "ClearCoat")
    link(radiance, attributes, "EmissiveColor")
    graph.material.set_editor_property("use_material_attributes", True)
    output(attributes, unreal.MaterialProperty.MP_MATERIAL_ATTRIBUTES)
    return attributes


def build_terrain(name, masked, array_fallback):
    graph = Graph(name, unreal.BlendMode.BLEND_MASKED if masked else unreal.BlendMode.BLEND_OPAQUE,
                  unreal.MaterialShadingModel.MSM_CLEAR_COAT)
    color = graph.node("VertexColor", -820, 0)
    light = graph.node("TextureCoordinate", -820, 100, coordinate_index=0)
    packed_material = graph.node("TextureCoordinate", -820, 180, coordinate_index=1)
    flags = graph.node("TextureCoordinate", -820, 260, coordinate_index=2)
    face_uv = graph.node("TextureCoordinate", -1100, -260, coordinate_index=3)
    tex_meta = graph.node("TextureCoordinate", -1100, -180, coordinate_index=4)
    ring0_atlas = graph.node("TextureObjectParameter", -1100, -90, parameter_name="ClipmapRing0Atlas",
                             texture=array_fallback,
                             sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR)
    use_ring0_atlas = graph.node("ScalarParameter", -1100, 30, parameter_name="ClipmapUseRing0Atlas",
                                 default_value=0.0)
    ring0_fade = graph.node("VectorParameter", -1100, 130, parameter_name="ClipmapRing0Fade",
                            default_value=unreal.LinearColor(20000.0, 25600.0, 0.0, 0.0))
    sky = graph.node("SkyAtmosphereDistantLightScatteredLuminance", -820, 360)
    sun = graph.node("SkyAtmosphereLightIlluminanceOnGround", -820, 430)
    light_direction = graph.node("SkyAtmosphereLightDirection", -820, 500)
    view = graph.node("CameraVectorWS", -820, 565)
    join = graph.loaded_chunk_mode()
    detail = graph.node("ScalarParameter", -820, 685, parameter_name="ClipmapSurfaceDetail", default_value=1.0)
    block_light = graph.node("TextureCoordinate", -1100, 250, coordinate_index=5)
    block_energy = graph.node("ScalarParameter", -1100, 330, parameter_name="ClipmapBlockLightEnergy",
                              default_value=0.0)
    moon_illuminance = graph.node("VectorParameter", -1100, 430, parameter_name="ClipmapMoonIlluminance",
                                  default_value=unreal.LinearColor(0, 0, 0, 0))
    moon_direction = graph.node("VectorParameter", -1100, 530, parameter_name="ClipmapMoonDirection",
                                default_value=unreal.LinearColor(0, 0, 1, 0))
    end_key = graph.node("VectorParameter", -1100, 610, parameter_name="ClipmapEndKey",
                         default_value=unreal.LinearColor(0, 0, 1, 0))
    end_key_color = graph.node("VectorParameter", -1100, 690, parameter_name="ClipmapEndKeyColor",
                               default_value=unreal.LinearColor(0, 0, 0, 1))
    high = graph.center_high()
    low = graph.center_low()
    bed = waterbed_material(graph, color, light, packed_material, block_light, face_uv, tex_meta)
    pigment = graph.custom("Voxel color and canopy coverage at the fine ring", """
return ClipmapSampleRing0Albedo(
    Parameters, Color.rgb, FaceUV, TexMeta, Ring0Atlas, Ring0AtlasSampler,
    UseRing0Atlas, Ring0Fade, High, Low);
""", 4, -610, -200, Color=color, FaceUV=face_uv, TexMeta=tex_meta,
        Ring0Atlas=ring0_atlas, UseRing0Atlas=use_ring0_atlas,
        Ring0Fade=(ring0_fade, "RGBA"), High=(high, "RGBA"), Low=(low, "RGBA"))
    terrain = graph.custom("Deferred transition and directional terrain visibility", """
LiveBase = 0.0;
[branch] if (Receiver > 0.5) return ReceiverEmission;
const float Leaf = step(1.5, Flags.y);
const float3 SurfaceColor = Pigment.rgb * lerp(1.0, 0.68 + 0.32 * Pigment.a, Leaf);
[branch] if (Overworld > 0.5)
{
    const float Visibility = ClipmapTerrainSun(Parameters, Heights, SunGridHigh, SunGridLow, LightDirection);
    if (SunGridHigh.w > 1.5) return Visibility.xxx;
    return ClipmapOverworldSolidRadiance(Parameters, SurfaceColor, Light, PackedMaterial.x, Flags.x,
        Sky, Sun, LightDirection, View, Join, Detail, BlockLight.x, BlockLightEnergy, MoonIlluminance, MoonDirection,
        Visibility, Leaf, ClipmapLiveLightingShare(Parameters, Join), LiveBase);
}
return ClipmapSolidRadiance(Parameters, SurfaceColor, Light, PackedMaterial.x, Flags.x,
    Sky, Sun, LightDirection, View, Join, BlockLight.x, BlockLightEnergy)
    + ClipmapEndKeyRadiance(SurfaceColor, Parameters.TangentToWorld[2], EndKey, EndKeyColor);
""", 3, -370, 0, outputs=(("LiveBase", 3),), Pigment=pigment, Light=light, PackedMaterial=packed_material, Flags=flags,
        Sky=sky, Sun=sun, LightDirection=light_direction, View=view, Join=join, Detail=detail,
        BlockLight=block_light, BlockLightEnergy=block_energy, MoonIlluminance=(moon_illuminance, "RGB"),
        MoonDirection=(moon_direction, "RGBA"),
        EndKey=(end_key, "RGBA"), EndKeyColor=(end_key_color, "RGB"),
        Receiver=bed["receiver"], ReceiverEmission=bed["emission"],
        Overworld=graph.overworld_mode(), **graph.sun_field())
    attributes = waterbed_outputs(graph, bed, terrain)
    if masked:
        coverage = graph.custom("Section mask and filtered leaf cutout", """
return Coverage * (Flags.y > 1.5 ? ClipmapCanopyCoverage(Parameters, Pigment.a) : 1.0);
""", 1, -275, 465, Coverage=graph.edge_coverage(), Flags=flags, Pigment=pigment)
        graph.opacity_mask(coverage, legacy=True, attributes=attributes)
    graph.save()


def build_voxy(name, translucent):
    graph = Graph(name, unreal.BlendMode.BLEND_TRANSLUCENT if translucent else unreal.BlendMode.BLEND_MASKED,
                  unreal.MaterialShadingModel.MSM_UNLIT if translucent else unreal.MaterialShadingModel.MSM_CLEAR_COAT)
    graph.material.set_editor_property("two_sided", True)

    def coord(index, y):
        return graph.node("TextureCoordinate", -1100, y, coordinate_index=index)

    def vector(name, rgba, y):
        return graph.node("VectorParameter", -1100, y, parameter_name=name, default_value=unreal.LinearColor(*rgba))

    light = coord(0, -300)
    face_flags = coord(2, -220)
    uv = coord(3, -140)
    slot = coord(4, -60)
    block = coord(5, 20)
    receiver_face = coord(6, 100)
    atlas = graph.node("TextureObjectParameter", -1100, 180, parameter_name="ClipmapVoxyModelAtlas",
                       texture=unreal.load_asset("/Engine/EngineResources/Black"),
                       sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR)
    sample = graph.custom("Voxy model texture and alpha", """
return ClipmapSampleVoxyProjection(Atlas, UV, Slot, Flags, Face.y, Tint.rgb, FaceSign, TRANSLUCENT);
""".replace("TRANSLUCENT", "true" if translucent else "false"), 4, -770, -100,
        includes=(VOXY_SHADER,), Atlas=atlas, UV=uv, Slot=slot, Flags=face_flags,
        Face=receiver_face, Tint=graph.node("VertexColor", -1100, 260),
        FaceSign=graph.node("TwoSidedSign", -1100, 340))
    native = graph.mask(sample, "rgb", -550, -160)
    model_opacity = graph.mask(sample, "a", -550, 360)

    sources = dict(Color=native, Light=light, FaceFlags=face_flags, BlockLight=block, Join=graph.loaded_chunk_mode(),
                   Overworld=graph.overworld_mode(),
                   Sky=graph.node("SkyAtmosphereDistantLightScatteredLuminance", -1100, 420),
                   Sun=graph.node("SkyAtmosphereLightIlluminanceOnGround", -1100, 500),
                   Direction=graph.node("SkyAtmosphereLightDirection", -1100, 580),
                   Eye=graph.node("CameraVectorWS", -1100, 660),
                   BlockEnergy=graph.node("ScalarParameter", -1100, 740, parameter_name="ClipmapBlockLightEnergy",
                                          default_value=0.0),
                   Moon=(vector("ClipmapMoonIlluminance", (0, 0, 0, 0), 820), "RGB"),
                   MoonDirection=(vector("ClipmapMoonDirection", (0, 0, 1, 0), 900), "RGBA"),
                   EndKey=(vector("ClipmapEndKey", (0, 0, 1, 0), 980), "RGBA"),
                   EndColor=(vector("ClipmapEndKeyColor", (0, 0, 0, 1), 1060), "RGB"))
    before_radiance = "float3 LiveBase = 0.0;"
    if not translucent:
        bed_uv = graph.custom("Terrain sprite orientation on immersed faces", """
return Face.y < 2.0 ? UV : Face.y < 4.0 ? float2(UV.x, -UV.y) : float2(UV.y, -UV.x);
""", 2, -820, -380, UV=uv, Face=receiver_face)
        roughness = graph.node("Constant", -1100, -380, r=0.95)
        bed = waterbed_material(graph, native, light, roughness, block, bed_uv, coord(7, -460), keep_color=True)
        sources.update(Receiver=bed["receiver"], ReceiverEmission=bed["emission"])
        before_radiance = "LiveBase = 0.0; [branch] if (Receiver > 0.5) return ReceiverEmission;"
    radiance = graph.custom("Voxy color and Minecraft scene lighting", before_radiance + """
FMaterialPixelParameters Lighting = Parameters;
if ((uint(round(FaceFlags.y)) & 2u) == 0u) Lighting.TangentToWorld[2] = float3(0.0, 0.0, 1.0);
[branch] if (Overworld > 0.5)
{
    const float Visibility = ClipmapTerrainSun(Parameters, Heights, SunGridHigh, SunGridLow, Direction);
    if (SunGridHigh.w > 1.5) return Visibility.xxx;
    const float Leaf = float((uint(round(FaceFlags.y)) & 8u) != 0u);
    return ClipmapOverworldSolidRadiance(Lighting, Color, Light, 0.95, 0.0, Sky, Sun, Direction,
        Eye, Join, 0.0, BlockLight.x, BlockEnergy, Moon, MoonDirection, Visibility, Leaf,
        LIVE_SHARE, LiveBase);
}
return ClipmapSolidRadiance(Lighting, Color, Light, 0.95, 0.0, Sky, Sun, Direction,
    Eye, Join, BlockLight.x, BlockEnergy) + ClipmapEndKeyRadiance(Color, Lighting.TangentToWorld[2], EndKey, EndColor);
""".replace("LIVE_SHARE", "0.0" if translucent else "ClipmapLiveLightingShare(Parameters, Join)"),
        3, -180, -100, outputs=() if translucent else (("LiveBase", 3),), **sources, **graph.sun_field())

    coverage = graph.edge_coverage()
    opacity = graph.custom("Loaded sections and Voxy model opacity", """
const uint Mask = uint(round(Flags.y));
const bool LeafFace = (Mask & 8u) != 0u && (FaceSign > 0.0 || (Mask & 4u) != 0u);
return Coverage * (LeafFace ? ClipmapCanopyCoverage(Parameters, ModelOpacity) : ModelOpacity);
""", 1, -180, 400, Coverage=coverage, ModelOpacity=model_opacity, Flags=face_flags,
        FaceSign=graph.node("TwoSidedSign", -1100, 1170))
    if translucent:
        output(radiance, unreal.MaterialProperty.MP_EMISSIVE_COLOR)
        output(opacity, unreal.MaterialProperty.MP_OPACITY)
    else:
        attributes = waterbed_outputs(graph, bed, radiance)
        graph.opacity_mask(opacity, legacy=True, attributes=attributes)
    graph.save()


def build_water(array_fallback):
    graph = Graph("M_ClipmapWater", unreal.BlendMode.BLEND_MASKED,
                  unreal.MaterialShadingModel.MSM_SINGLE_LAYER_WATER)
    graph.material.set_editor_property("refraction_method", unreal.RefractionMode.RM_PIXEL_NORMAL_OFFSET)

    def scalar(name, default, y):
        return graph.node("ScalarParameter", -1100, y, parameter_name=name, default_value=default)

    def vector(name, default, y):
        return graph.node("VectorParameter", -1100, y, parameter_name=name, default_value=unreal.LinearColor(*default))

    def texture(name, asset_path, y, sampler=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR):
        asset = unreal.load_asset(asset_path)
        if not asset:
            raise RuntimeError(f"Missing water texture {asset_path}")
        return graph.node("TextureObjectParameter", -1100, y, parameter_name=name, texture=asset, sampler_type=sampler)

    color = graph.node("VertexColor", -1100, -100)
    derivatives = graph.node("TextureObjectParameter", -1100, 40, parameter_name="DerivativesTex",
                             texture=array_fallback,
                             sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR)
    moments = graph.node("TextureObjectParameter", -1100, 180, parameter_name="SlopeMomentsTex",
                         texture=array_fallback,
                         sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR)
    ready = scalar("WaterSimReady", 0.0, 320)
    wind = scalar("WindStrength", 0.18, 410)
    smoothing = scalar("WaterSmoothing", 0.0, 950)
    water_p1 = scalar("WaterP1", 1.0, 500)
    water_p2 = scalar("WaterP2", 1.0, 590)
    water_p3 = scalar("WaterP3Enabled", 0.0, -1510)
    eye_in_water = scalar("WaterEyeInWater", 0.0, -1430)
    reflection_haze = scalar("WaterReflectionHaze", 0.0, 680)
    rain = scalar("LocalRain", 0.0, 770)
    global_rain = scalar("GlobalWaterRain", 0.0, -2950)
    storm = scalar("StormWaterTurbidity", 0.0, 860)
    gray = "/Engine/EngineResources/Gray"
    precip_grid = texture("PrecipGrid", gray, -3040)
    precip_valid = scalar("PrecipGridValid", 0.0, -3240)
    precip_origin = vector("PrecipGridOrigin", (0, 0, 256, -64), -3330)
    water_grid = texture("WaterGrid", gray, -3510)
    water_field = texture("WaterField", gray, -3700)
    water_surface = texture("WaterSurface", gray, -3900)
    water_info = vector("WaterGridInfo", (0, 0, -64, 0), -4090)
    boundary_atlas = texture("WaterBoundaryTint", gray, -4300)
    boundary_info = vector("WaterBoundaryInfo", (0, 0, 0, 0), -4490)
    boundary_bounds = vector("WaterBoundaryBounds", (0, 0, 0, 0), -4650)
    water_ripple = texture("WaterRipple", gray, -4820)
    ripple_topology = texture("WaterRippleTopology", gray, -5380)
    ripple_layers = scalar("WaterRippleLayers", 0.0, -5570)
    ripple_domain = vector("WaterRippleInfo", (0, 0, 0, 0), -5010)
    ripple_rain = scalar("WaterRippleRain", 0.0, -5190)
    water_tint = graph.custom("Near water corner colors at the committed chunk boundary", """
#if PIXELSHADER
return McWaterBoundaryTint(Parameters, Atlas, Info, Bounds, Color.rgb);
#else
return Color.rgb;
#endif
""", 3, -680, -4320, includes=(WATER_BOUNDARY_TINT,), Atlas=boundary_atlas,
        Info=(boundary_info, "RGBA"), Bounds=(boundary_bounds, "RGBA"), Color=color)
    site = graph.custom("Water column data for rain exposure and turbidity", """
Coverage = 0.0;
#if PIXELSHADER
const float Role = Parameters.TangentToWorld[2].z > 0.5 ? 0.0 : 1.0;
return McWaterSite(Parameters, Grid, Field, Surface, WaterInfo.xyz, WaterInfo.w, max(P1, P3), Role, Coverage);
#else
return float4(-1.0, 0.0, 0.0, 0.0);
#endif
""", 4, -650, -3390, outputs=(("Coverage", 1),), includes=(WATER_P1,),
        Grid=water_grid, Field=water_field, Surface=water_surface, WaterInfo=(water_info, "RGBA"),
        P1=water_p1, P3=water_p3)
    exposure = graph.custom("Precipitation exposure on the water surface", """
#if PIXELSHADER
return McWaterRainWithLocalRipple(Parameters, Grid, Origin.xyz, Valid, LocalRain, GlobalRain,
    P1, 0.0, Site, Coverage, Domain.xyz, RippleRain, WaterInfo.xyz);
#else
return 0.0;
#endif
""", 1, -420, -3120, includes=(WATER_REFLECTION,), Grid=precip_grid, Origin=(precip_origin, "RGBA"), Valid=precip_valid,
        P1=water_p1, LocalRain=rain, GlobalRain=global_rain, Site=site, Coverage=(site, "Coverage"),
        Domain=(ripple_domain, "RGBA"), RippleRain=ripple_rain, WaterInfo=(water_info, "RGBA"))
    ripples = graph.custom("Shared free-surface ripple at the near boundary", """
#if PIXELSHADER
const float Role = Parameters.TangentToWorld[2].z > 0.5 ? 0.0 : 1.0;
return McWaterLayeredRipple(Parameters, Ripple, Domain, WaterInfo.xyz, Site, Coverage, Role, Topology, Layers).xy;
#endif
return 0.0;
""", 2, -420, -4640, includes=(WATER_REFLECTION,), Ripple=water_ripple, Domain=(ripple_domain, "RGBA"),
        Topology=ripple_topology, Layers=ripple_layers,
        WaterInfo=(water_info, "RGBA"), Site=site, Coverage=(site, "Coverage"))
    ice = graph.custom("Damping near ice in the shared water field", """
#if PIXELSHADER
[branch] if (Coverage > 0.0)
    return McWaterIce(Parameters, Field, Origin.xyz, Site, Enabled);
#endif
return 0.0;
""", 1, -410, -2870, includes=(WATER_REFLECTION,), Field=water_field, Origin=(water_info, "RGBA"),
        Site=site, Coverage=(site, "Coverage"), Enabled=water_p3)
    waves = graph.custom("Shared water column weights for the three FFT bands", """
#if PIXELSHADER
return McWaterP1Waves(Site, Coverage, P1, 0.0, Ice, Smoothing);
#else
return 1.0;
#endif
""", 3, -400, -2750, includes=(WATER_P1,), Site=site, Coverage=(site, "Coverage"), P1=water_p1, Ice=ice, Smoothing=smoothing)
    depth = graph.node("SceneDepthWithoutWater", -670, -950)
    pixel_depth = graph.node("PixelDepth", -670, -850)
    bed = graph.custom("Water column depth from opaque geometry", """
#if PIXELSHADER
return McWaterVerticalDepth(Parameters, SceneDepth);
#else
return 0.0;
#endif
""", 1, -480, -950, SceneDepth=depth)
    surface = graph.custom("FFT wave normal and LEAN slope-variance roughness",
                           "return ClipmapWaterSurfaceWithExposure(Parameters, Derivatives, Moments, Ready, Wind, Waves, Exposure, Ripple, Smoothing);",
                           4, -600, 120, Derivatives=derivatives, Moments=moments, Ready=ready, Wind=wind, Waves=waves,
                           Exposure=exposure, Ripple=ripples, Smoothing=smoothing)
    output(graph.mask(surface, "rgb", -260, 80), unreal.MaterialProperty.MP_NORMAL)
    output(graph.mask(surface, "a", -260, 180), unreal.MaterialProperty.MP_ROUGHNESS)
    output(graph.node("Constant", -260, -20, r=0.0), unreal.MaterialProperty.MP_METALLIC)

    coverage = graph.edge_coverage()
    transmission = graph.custom("Atmospheric grazing reflection transmission", """
#if PIXELSHADER
// The horizon is defined by actual available columns as well as the view radius.
// Suppress the last post-fog reflection before the surface itself dithers out.
const float Air = McWaterReflectionTransmission(Parameters, 0.0, Haze);
return Air * (1.0 - smoothstep(0.0, 0.9, EdgeHaze));
#else
return 1.0;
#endif
""", 1, -410, 290, includes=(WATER_REFLECTION,), Haze=reflection_haze, EdgeHaze=(coverage, "Haze"))
    output(graph.custom("Water IOR 1.333", "return 0.255 * Transmission;", 1, -240, 290,
                        Transmission=transmission), unreal.MaterialProperty.MP_SPECULAR)
    output(graph.node("Constant3Vector", -260, -140, constant=unreal.LinearColor(0.0, 0.0, 0.0, 1.0)),
           unreal.MaterialProperty.MP_BASE_COLOR)
    output(graph.node("Constant", -260, -70, r=0.012), unreal.MaterialProperty.MP_OPACITY)
    refraction = graph.custom("Shared pixel-normal water refraction", """
#if PIXELSHADER
return McWaterRefraction(Parameters, Depth, SceneD, PixelD, P1, 0.0, 0.0, Smoothing);
#else
return 1.0;
#endif
""", 1, -240, -530, Depth=bed, SceneD=depth, PixelD=pixel_depth, P1=water_p1, Smoothing=smoothing)
    output(refraction, unreal.MaterialProperty.MP_REFRACTION)
    density = graph.custom("Shared water path from the connected column field", """
#if PIXELSHADER
[branch] if (Parameters.TangentToWorld[2].z > 0.5 && Coverage > 0.0)
    return McWaterP1Density(Parameters, Grid, Field, WaterInfo.xyz, WaterInfo.w, SceneD, PixelD,
        Refraction, float2(0.0, 0.0), 0.0, Site, Coverage, P1, EyeInWater);
#endif
return 1.0;
""", 1, -440, 500, includes=(WATER_P1,), Grid=water_grid, Field=water_field, WaterInfo=(water_info, "RGBA"),
        SceneD=depth, PixelD=pixel_depth, Refraction=refraction, Site=site, Coverage=(site, "Coverage"),
        P1=water_p1, EyeInWater=eye_in_water)
    optics = graph.custom("Shared biome absorption, scattering and phase", """
float3 Abs, Scat;
float G;
McWaterOpticalPreset(Tint, Abs, Scat, G);
McWaterVolumeCoefficients(Tint, WaterP2, Storm, Site, Coverage, Ice, Scale.rg, Abs, Scat);
Absorption = Abs * Density;
PhaseG = lerp(0.40, G, saturate(WaterP2));
return Scat * Density;
""", 3, -260, 410, outputs=(("Absorption", 3), ("PhaseG", 1)), Tint=water_tint, WaterP2=water_p2, Density=density,
        Site=site, Coverage=(site, "Coverage"), Ice=ice, Storm=storm, Scale=(vector("WaterOpticalScale", (1, 1, 0, 0), 950), "RGBA"))
    volume = graph.node("SingleLayerWaterMaterialOutput", 120, 380)
    scattering, absorption, phase, scale = library.get_material_expression_input_names(volume)
    link(optics, volume, scattering)
    link(optics, volume, absorption, "Absorption")
    link(optics, volume, phase, "PhaseG")
    caustics = graph.custom("Shared bottom caustic transmission", """
#if PIXELSHADER
return UseScene > 0.5 ? 1.0 : McWaterCausticColor(Parameters, Caustics, SceneD, PixelD, Refraction,
                                               SunDirection.xyz, SunPower, Ready, Waves.y);
#else
return 1.0;
#endif
""", 3, -240, -350, Caustics=graph.node("TextureObjectParameter", -1100, -1020, parameter_name="CausticsTex",
        texture=array_fallback, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR),
        SceneD=depth, PixelD=pixel_depth, Refraction=refraction, SunDirection=(vector("WaterSunDirection", (0, 0, 1, 0), -1230), "RGBA"),
        SunPower=scalar("SunCaustics", 0.0, -1140), Ready=ready, Waves=waves, UseScene=scalar("UseSceneCaustics", 0.0, -1320))
    link(caustics, volume, scale)
    reflection = graph.custom("Shared sky, moon, and weather reflections", """
#if PIXELSHADER
return McWaterP3Reflection(Parameters, Strike, Flash.xy, Site, Coverage, 0.0, Surface.a, 0.0, Transmission,
    P3, Fallback, NightEnabled, Night, NightSampler, Moon, MoonGain, Diameter, Albedo, AlbedoSampler, Relief, ReliefSampler);
#else
return 0.0;
#endif
""", 3, 120, -400, includes=(WATER_REFLECTION,), Surface=surface, Transmission=transmission,
        Site=site, Coverage=(site, "Coverage"), P3=water_p3, Fallback=scalar("WaterSkyFallback", 0.0, -1610),
        NightEnabled=scalar("WaterNightReflectionEnabled", 0.0, -1710),
        Night=texture("WaterNightProjection", "/Engine/EngineResources/Black", -1800),
        Strike=(vector("WaterStrike", (0, 0, 0, 0), -1990), "RGBA"), Flash=(vector("WaterSkyFlash", (0, 1, 0, 0), -2180), "RGBA"),
        Moon=(vector("WaterNightMoon", (0, 0, 1, 4), -2370), "RGBA"), MoonGain=scalar("WaterNightMoonGlintScale", 0.0, -2560),
        Diameter=scalar("MoonAngularDiameterDegrees", 2.9, -2650),
        Albedo=texture("LunarAlbedo", "/Game/Bridge/LunarSky/T_McMoonAlbedo_4K", -2740, unreal.MaterialSamplerType.SAMPLERTYPE_COLOR),
        Relief=texture("LunarRelief", "/Game/Bridge/LunarSky/T_McMoonNormal_4K", -2930, unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL))
    output(reflection, unreal.MaterialProperty.MP_EMISSIVE_COLOR)

    graph.opacity_mask(coverage)
    graph.save()


fallback_array = ensure_array_fallback()
command_line = unreal.SystemLibrary.get_command_line()
if "-ClipmapVoxyOnly" in command_line:
    build_voxy("M_ClipmapVoxyMasked", translucent=False)
    build_voxy("M_ClipmapVoxyTranslucent", translucent=True)
else:
    if "-ClipmapWaterOnly" not in command_line and "-ClipmapWaterAndEdge" not in command_line:
        build_terrain("M_ClipmapTerrain", masked=False, array_fallback=fallback_array)
    if "-ClipmapWaterOnly" not in command_line:
        build_terrain("M_ClipmapTerrainEdge", masked=True, array_fallback=fallback_array)
    if "-ClipmapTerrainOnly" not in command_line:
        build_water(array_fallback=fallback_array)
    if not any(flag in command_line for flag in ("-ClipmapWaterOnly", "-ClipmapWaterAndEdge")):
        build_voxy("M_ClipmapVoxyMasked", translucent=False)
        build_voxy("M_ClipmapVoxyTranslucent", translucent=True)
