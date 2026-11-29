"""Generate the unlit multi-layer parallax cosmos material for End Portal and End Gateway blocks."""

from pathlib import Path
import sys

import unreal

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from create_terrain_materials import assets, custom_inputs, library, link, output, tools


END_PORTAL_SHADER = """
    const float3 Colors[16] = {
        float3(0.022087, 0.098399, 0.110818),
        float3(0.011892, 0.095924, 0.089485),
        float3(0.027636, 0.101689, 0.100326),
        float3(0.046564, 0.109883, 0.114838),
        float3(0.064901, 0.117696, 0.097189),
        float3(0.063761, 0.086895, 0.123646),
        float3(0.084817, 0.111994, 0.166380),
        float3(0.097489, 0.154120, 0.091064),
        float3(0.106152, 0.131144, 0.195191),
        float3(0.097721, 0.110188, 0.187229),
        float3(0.133516, 0.138278, 0.148582),
        float3(0.070006, 0.243332, 0.235792),
        float3(0.196766, 0.142899, 0.214696),
        float3(0.047281, 0.315338, 0.321970),
        float3(0.204675, 0.390010, 0.302066),
        float3(0.080955, 0.314821, 0.661491)
    };

#if RAYHITGROUPSHADER
    float2 uv0 = frac(WorldPos.xy * 0.0025 + WorldPos.z * 0.00125);
#else
    // Match OpenGL projection_from_position(gl_Position): origin at bottom-left, [0, 1].
    float2 uv0 = float2(ViewportUV.x, 1.0 - ViewportUV.y);
#endif

    // Vanilla accumulates in sRGB space; dynamic textures are uploaded with SRGB=true.
    float3 skySrgb = pow(saturate(Texture2DSampleLevel(EndSky, EndSkySampler, uv0, 0).rgb), 1.0 / 2.2);
    float3 srgbColor = skySrgb * Colors[0];

    float gameTime = frac(PortalTime / 1200.0);
    int layerCount = (int)clamp(round(PortalLayers), 1.0, 16.0);
    [loop] for (int i = 0; i < 16; ++i)
    {
        if (i >= layerCount)
        {
            break;
        }
        float layer = (float)(i + 1);
        float angle = radians((layer * layer * 4321.0 + layer * 9.0) * 2.0);
        float s, c;
        sincos(angle, s, c);
        float scale = (4.5 - layer * 0.25) * 2.0;
        float2 rotated = float2(uv0.x * c - uv0.y * s, uv0.x * s + uv0.y * c) * scale;
        float2 translated = rotated + float2(17.0 / layer, (2.0 + layer / 1.5) * (gameTime * 1.5));
        float2 layerUv = translated * 0.5 + 0.25;
        float3 portalSrgb = pow(saturate(Texture2DSampleLevel(EndPortal, EndPortalSampler, layerUv, 0).rgb), 1.0 / 2.2);
        srgbColor += portalSrgb * Colors[i];
    }
    return pow(saturate(srgbColor), 2.2) * 1.15;
"""


name = "M_McEndPortal"
path = f"/Game/Bridge/{name}"
material = assets.load_asset(path) if assets.does_asset_exist(path) else tools.create_asset(
    name, "/Game/Bridge", unreal.Material, unreal.MaterialFactoryNew()
)
if not material:
    raise RuntimeError(f"Could not create {path}")
library.delete_all_material_expressions(material)
material.set_editor_property("blend_mode", unreal.BlendMode.BLEND_OPAQUE)
material.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_UNLIT)
material.set_editor_property("two_sided", True)


def node(kind, x, y, **properties):
    expression = library.create_material_expression(material, getattr(unreal, f"MaterialExpression{kind}"), x, y)
    for key, value in properties.items():
        expression.set_editor_property(key, value)
    return expression


end_sky = node("TextureObjectParameter", -880, -340, parameter_name="EndSkyTexture",
               texture=unreal.load_asset("/Engine/EngineResources/WhiteSquareTexture"),
               sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
end_portal = node("TextureObjectParameter", -880, -140, parameter_name="EndPortalTexture",
                  texture=unreal.load_asset("/Engine/EngineResources/WhiteSquareTexture"),
                  sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
layers = node("ScalarParameter", -880, 60, parameter_name="PortalLayers", default_value=15.0)
portal_time = node("ScalarParameter", -880, 180, parameter_name="PortalTime", default_value=0.0)
screen_pos = node("ScreenPosition", -880, 310)
world_pos = node("WorldPosition", -880, 440)

cosmos = node("Custom", -440, -140,
              description="Minecraft End Portal / Gateway 15-16 layer parallax cosmos",
              code=END_PORTAL_SHADER,
              output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT3,
              inputs=custom_inputs("EndSky", "EndPortal", "PortalLayers", "PortalTime", "ViewportUV", "WorldPos"))
link(end_sky, cosmos, "EndSky")
link(end_portal, cosmos, "EndPortal")
link(layers, cosmos, "PortalLayers")
link(portal_time, cosmos, "PortalTime")
link(screen_pos, cosmos, "ViewportUV")
link(world_pos, cosmos, "WorldPos")

exposed = node("EyeAdaptationInverse", -120, -140)
light_pin, alpha_pin = library.get_material_expression_input_names(exposed)
link(cosmos, exposed, light_pin)
link(node("Constant", -360, 100, r=1.0), exposed, alpha_pin)
output(exposed, unreal.MaterialProperty.MP_EMISSIVE_COLOR)

library.recompile_material(material)
if not assets.save_loaded_asset(material, False):
    raise RuntimeError(f"Could not save {name}")
unreal.log(f"MCUE_END_PORTAL_MATERIAL_SAVED {name}")
