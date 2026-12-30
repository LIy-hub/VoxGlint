"""F4.6F generation hooks. The caller owns water graph wiring and asset build order."""
import unreal
from create_terrain_materials import link

HABITAT = "/MinecraftUEViewer/Private/McFluidHabitat.ush"
P3 = "/MinecraftUEViewer/Private/McWaterP3.ush"
GRAY = "/Engine/EngineResources/Gray"


def sample(graph, mode, old_ice):
    field = graph.texture(GRAY, "HabitatField", -1920, -3680, linear=True)
    info = graph.vector_param("HabitatInfo", unreal.LinearColor(0, 0, 0, 0), -1920, -3840)
    ctrl = graph.vector_param("HabitatControl", unreal.LinearColor(0, 0, 0, 0), -1920, -3970)
    profile = ((graph.node("VertexColor", -1920, -4120), "A")
               if graph.material.get_name() == "M_McFluidWater" else graph.scalar(0.0, -1920, -4120))
    habitat = graph.custom("Connected ice, bed extinction, suspension and wind exposure", """
        #if PIXELSHADER
        if (Profile > .5) return float4(BaseIce,0,0,1);
        return McHabitatSample(Parameters, Field, Info, Control, Mode.x, BaseIce);
        #else
        return float4(BaseIce,0,0,1);
        #endif
        """, 4, -1550, -3710, include_paths=(HABITAT,), Field=field, Mode=mode, Profile=profile,
        Info=(info, "RGBA"), Control=(ctrl, "RGBA"), BaseIce=old_ice)
    return graph.mask(habitat, "r", -1130, -3660), habitat


def fetch(graph, waves, habitat):
    return graph.custom("Fetch for the actual wind direction", """
        return Waves * lerp(float3(0.55,0.76,0.88),float3(1,1,1),saturate((Habitat.w-.67)/.33));
        """, 3, -240, -3630, Waves=waves, Habitat=habitat)


# Appended once to each SLW output, after the base coefficients have been resolved.
# An explicit profile has absolute authority; sediment only alters the near-bed optical path.
COEFFICIENTS = """
    if (ProfileMask <= 0.5)
    {
        Abs *= 1.0 + Habitat.y;
        Scat *= 1.0 + max(0.0, Habitat.y);
        Abs += Habitat.z * float3(.0026, .0034, .0052) * OpticalScale.r;
        Scat += Habitat.z * float3(.0015, .0011, .00063) * OpticalScale.g;
    }
"""


def build(graph_class):
    graph = graph_class("M_McFluidHabitat", unreal.MaterialShadingModel.MSM_DEFAULT_LIT,
                        unreal.BlendMode.BLEND_TRANSLUCENT)
    graph.material.set_editor_property("two_sided", True)
    graph.material.set_editor_property("translucency_lighting_mode",
                                       unreal.TranslucencyLightingMode.TLM_SURFACE_PER_PIXEL_LIGHTING)
    graph.material.set_editor_property("output_translucent_velocity", True)
    graph.material.set_editor_property("max_world_position_offset_displacement", 32.0)
    uv = graph.node("TextureCoordinate", -940, -650, coordinate_index=0)
    delta = graph.node("TextureCoordinate", -940, -500, coordinate_index=1)
    detail = graph.node("TextureCoordinate", -940, -340, coordinate_index=2)
    color = graph.node("VertexColor", -940, -170)
    style = graph.custom("Faceted edge and 4 x 4 pixel variation", """
        float2 Tile = floor(UV * 4.0);
        float Highlight = step(3.0, max(Tile.x,Tile.y));
        float Grain = frac(Tile.x*.71 + Tile.y*.37);
        return lerp(Color.rgb*(.79+.26*Grain),float3(.53,.81,.94),fmod(Ice.y,2.0)*Highlight*.46);
        """, 3, -410, -640, UV=uv, Color=color, Ice=detail)
    graph.output(style, "BASE_COLOR")
    graph.output(graph.custom("Wet edge transmission", """
        float Edge = saturate(length(UV-.5)*2.0);
        return Alpha * lerp(1.0,.65+.34*Edge,fmod(Detail.y,2.0));
        """, 1, -410, -460, UV=uv, Alpha=(color, "A"), Detail=detail), "OPACITY")
    graph.output(graph.custom("Ice and organic surface roughness",
                             "return lerp(.41,.128,fmod(Detail.y,2.0));", 1, -410, -260, Detail=detail), "ROUGHNESS")

    # Deltas are measured in UE centimetres. Birth and slot changes without a predecessor
    # use zero delta. Both wind/ripple sources are owned by the existing water system.
    previous = graph.node("PreviousFrameSwitch", -580, 380)
    zero = graph.custom("This frame", "return float3(0,0,0);", 3, -880, 200, Detail=detail)
    motion = graph.custom("Previous center relative to current center",
                          "return float3(Delta,Detail.x);", 3, -880, 380, Delta=delta, Detail=detail)
    link(zero, previous, "Current Frame")
    link(motion, previous, "Previous Frame")
    inputs = {}
    for i, name in enumerate(("WaterGrid", "WaterField", "WaterRipple", "WaterRippleTopology",
                              "DisplacementFoamTex", "WaterHandoffSections")):
        asset = "/Game/Bridge/T_WaterArrayFallback" if name == "DisplacementFoamTex" else GRAY
        inputs[name] = graph.texture(asset, name, -1400, 60+i*138, linear=True)
    for i, name in enumerate(("WaterGridInfo", "WaterRippleInfo", "WaterHandoffInfo")):
        inputs[name] = (graph.vector_param(name, unreal.LinearColor(0, 0, 0, 0), -1400, 960+i*135), "RGBA")
    for i, name in enumerate(("WindStrength", "WaterWpoEnabled", "WaterRippleLayers", "WaterSimReady")):
        inputs[name] = graph.scalar_param(name, 0, -920, 680+i*125)
    offset = graph.custom("Follow the same water displacement once", """
        #if VERTEXSHADER
        return Previous + McWaterLayeredGeometryOffset(Parameters,WaterGrid,WaterField,WaterGridInfo,
            DisplacementFoamTex,WaterRipple,WaterRippleInfo,WaterHandoffSections,WaterHandoffInfo,
            Detail.y>=2.0 ? 64.0/255.0 : 0.0,WindStrength,WaterWpoEnabled,WaterSimReady,WaterRippleTopology,WaterRippleLayers);
        #else
        return 0.0;
        #endif
        """, 3, -280, 260, include_paths=(P3,), Previous=previous, Detail=detail, **inputs)
    graph.output(offset, "WORLD_POSITION_OFFSET")
    graph.save(check_compile=True)
