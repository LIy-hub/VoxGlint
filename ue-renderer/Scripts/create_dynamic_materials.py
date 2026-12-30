"""Generate the surface materials for the dynamic mesh stream."""

import os
from pathlib import Path
import sys

import unreal

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from create_terrain_materials import assets, custom_inputs, library, link, output, tools


DYNAMIC_SAMPLE = """
    // The terrain texture can change its filter at runtime. Dynamic draws use the
    // same animated texels with the original point-clamped atlas sampling.
    [branch] if (PointSampleBlockAtlas > 0.5)
        return Texture2DSampleLevel(Source, GlobalPointClampedSampler, UV, 0);
    return Texture2DSampleLevel(Source, SourceSampler, UV, 0);
"""

DYNAMIC_TEXT_SAMPLE = """
    // Keep world text and maps pixel-sharp up close, and use a tight 4-tap RGSS
    // filter on minification so 1-texel strokes stay stable under TSR without
    // bleeding across font-atlas cell padding.
    float4 center = Texture2DSampleLevel(Source, GlobalPointClampedSampler, UV, 0);
#if RAYHITGROUPSHADER
    return center;
#else
    float2 size = 1.0;
    Source.GetDimensions(size.x, size.y);
    float2 dx = ddx(UV);
    float2 dy = ddy(UV);
    float2 footprint = max(abs(dx), abs(dy)) * max(size, 1.0);
    float maxFootprint = max(footprint.x, footprint.y);
    if (maxFootprint <= 0.75)
        return center;

    float clampScale = min(1.0, 1.5 / max(maxFootprint, 1.e-5));
    float2 stepX = dx * clampScale;
    float2 stepY = dy * clampScale;
    const float2 taps[4] = {
        float2(0.125, 0.375), float2(-0.125, -0.375),
        float2(0.375, -0.125), float2(-0.375, 0.125)
    };
    float alphaSum = 0.0;
    float maxAlpha = 0.0;
    float3 weightedRgb = 0.0;
    [unroll] for (int i = 0; i < 4; ++i)
    {
        float4 s = Texture2DSampleLevel(Source, GlobalPointClampedSampler,
                                        UV + stepX * taps[i].x + stepY * taps[i].y, 0);
        alphaSum += s.a;
        maxAlpha = max(maxAlpha, s.a);
        weightedRgb += s.rgb * s.a;
    }
    float avgAlpha = alphaSum * 0.25;
    float stableAlpha = lerp(avgAlpha, max(avgAlpha, maxAlpha * 0.5), saturate((maxFootprint - 0.75) * 0.5));
    float3 stableRgb = alphaSum > 1.e-4 ? (weightedRgb / alphaSum) : center.rgb;
    float blend = smoothstep(0.75, 1.5, maxFootprint);
    return lerp(center, float4(stableRgb, stableAlpha), blend);
#endif
"""


def camera_transmission(node):
    # These surfaces are drawn after the opaque scene has been filtered. Stop
    # the eye ray at the fragment, so a foreground mob is never tinted by a
    # window behind it. First-person items and HUD use a separate path.
    position = node("WorldPosition", -855, 1450,
                    world_position_shader_offset=unreal.WorldPositionIncludedOffsets.WPT_CAMERA_RELATIVE_NO_OFFSETS)
    transmission = node("Custom", -555, 1450, description="Window transmission to a translucent entity",
                        code="""
#if PIXELSHADER
    float3 Eye = View.TranslatedWorldCameraOrigin;
    float3 Ray = Position - Eye;
    float Distance = length(Ray);
    return Distance > 1.e-4 ? McGlassTrace(Eye, Ray/Distance, Distance) : float3(1,1,1);
#else
    return float3(1,1,1);
#endif
""", output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT3, inputs=custom_inputs("Position"),
                        include_file_paths=["/MinecraftUEViewer/Private/McGlassTrace.ush"])
    link(position, transmission, "Position")
    return transmission


def attenuate(node, source, transmission, x, y):
    value = node("Multiply", x, y)
    link(source, value, "A")
    link(transmission, value, "B")
    return value


def build(name, translucent, first_person=False, text_surface=False, submerged_item=False):
    path = f"/Game/Bridge/{name}"
    material = assets.load_asset(path) if assets.does_asset_exist(path) else tools.create_asset(
        name, "/Game/Bridge", unreal.Material, unreal.MaterialFactoryNew()
    )
    if not material:
        raise RuntimeError(f"Could not create {path}")
    library.delete_all_material_expressions(material)
    material.set_editor_property("blend_mode", unreal.BlendMode.BLEND_TRANSLUCENT if translucent
                                 else unreal.BlendMode.BLEND_MASKED)
    material.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_DEFAULT_LIT)
    if translucent:
        material.set_editor_property("translucency_lighting_mode",
                                     unreal.TranslucencyLightingMode.TLM_SURFACE_PER_PIXEL_LIGHTING)
    material.set_editor_property("two_sided", not text_surface)
    material.set_editor_property("opacity_mask_clip_value", 0.18 if text_surface else 0.1)

    def node(kind, x, y, **properties):
        expression = library.create_material_expression(material, getattr(unreal, f"MaterialExpression{kind}"), x, y)
        for key, value in properties.items():
            expression.set_editor_property(key, value)
        return expression

    texture = node("TextureObjectParameter", -1060, -550, parameter_name="DynamicTexture",
                   texture=unreal.load_asset("/Engine/EngineResources/WhiteSquareTexture"),
                   sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    uv = node("TextureCoordinate", -1060, -400)
    point_atlas = node("ScalarParameter", -1060, -270, parameter_name="PointSampleBlockAtlas")
    sample = node("Custom", -850, -500,
                  description="Minecraft dynamic text RGSS sampling" if text_surface else "Minecraft dynamic texture sampling",
                  code=DYNAMIC_TEXT_SAMPLE if text_surface else DYNAMIC_SAMPLE,
                  output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT4,
                  inputs=custom_inputs("Source", "UV") if text_surface else custom_inputs("Source", "UV", "PointSampleBlockAtlas"))
    link(texture, sample, "Source")
    link(uv, sample, "UV")
    if not text_surface:
        link(point_atlas, sample, "PointSampleBlockAtlas")
    sample_rgb = node("ComponentMask", -630, -340, r=True, g=True, b=True, a=False)
    sample_alpha = node("ComponentMask", -630, -155, r=False, g=False, b=False, a=True)
    link(sample, sample_rgb)
    link(sample, sample_alpha)
    vertex = node("VertexColor", -720, 0)
    light = node("TextureCoordinate", -720, 220, coordinate_index=1)
    overlay = node("TextureCoordinate", -720, 920, coordinate_index=2)
    glint = node("TextureCoordinate", -720, 1060, coordinate_index=3)
    mode_param = node("ScalarParameter", -600, 800, parameter_name="BlockEmissionMode")
    color = node("Custom", -400, -250, description="Minecraft vertex tint and damage overlay", code="""
        float3 Base = RGB * pow(saturate(Tint), 2.2);
        float3 Flash = lerp(Base, 1.0.xxx, Overlay.x * (1.0 - Overlay.y) * 0.75);
        return lerp(Flash, Base * float3(1.0, 0.075, 0.045), Overlay.y);
    """, output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT3, inputs=custom_inputs("RGB", "Tint", "Overlay"))
    link(sample_rgb, color, "RGB")
    link(vertex, color, "Tint")
    link(overlay, color, "Overlay")
    alpha = node("Multiply", -160, 190)
    link(sample_alpha, alpha, "A")
    link(vertex, alpha, "B", "A")
    opacity = unreal.MaterialProperty.MP_OPACITY if translucent else unreal.MaterialProperty.MP_OPACITY_MASK
    if submerged_item:
        # Single Layer Water refracts the opaque scene before drawing translucency.
        # Temporal coverage keeps fractional item alpha in that opaque scene.
        dither = node("MaterialFunctionCall", -120, 300)
        dither.set_material_function(unreal.load_asset(
            "/Engine/Functions/Engine_MaterialFunctions02/Utility/DitherTemporalAA"))
        threshold = next(str(pin) for pin in library.get_material_expression_input_names(dither)
                         if str(pin).startswith("Alpha Threshold"))
        link(alpha, dither, threshold)
        alpha = dither
    output(alpha, opacity)

    light_code = """
        if (Mode > 3.5 && Mode < 4.5) return RGB * 3.0;
        float3 Block = float3(1.0, 0.66, 0.37) * (BlockFill * pow(Light.x, 3.0));
        float y = dot(Pigment, float3(.2126, .7152, .0722));
        float mask = 0;
        if (Mode > .5 && Mode < 1.5) {
            float jewel = max(min(Pigment.g, Pigment.b) - .78 * Pigment.r, min(Pigment.r, Pigment.b) - Pigment.g);
            mask = smoothstep(.018, .16, jewel);
        } else if (Mode > 1.5 && Mode < 2.5) {
            mask = smoothstep(.018, .36, min(Pigment.g, Pigment.b) - .85 * Pigment.r);
        } else if (Mode > 2.5 && Mode < 3.5) mask = smoothstep(.19, .51, y);
        bool blockPart = Mode > 0.5 && Mode < 3.5;
        return RGB * (mask * 48.0 + (blockPart ? 0 : Block) + SkyFill * pow(Light.y, 4.0) + AmbientFloor.rgb);
    """
    emission = node("Custom", -100, -150, description="Minecraft packed light", code=light_code,
                    output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT3,
                    inputs=custom_inputs("RGB", "Pigment", "Mode", "Light", "BlockFill", "SkyFill", "AmbientFloor"))
    link(color, emission, "RGB")
    link(sample_rgb, emission, "Pigment")
    link(mode_param, emission, "Mode")
    link(light, emission, "Light")
    block_fill = node("ScalarParameter", -700, 390, parameter_name="FallbackBlockFill")
    sky_fill = node("VectorParameter", -700, 550, parameter_name="FallbackSkyFill",
                    default_value=unreal.LinearColor(0, 0, 0, 0))
    ambient_floor = node("VectorParameter", -700, 710, parameter_name="AmbientFloor",
                         default_value=unreal.LinearColor(0, 0, 0, 0))
    link(block_fill, emission, "BlockFill")
    link(sky_fill, emission, "SkyFill")
    link(ambient_floor, emission, "AmbientFloor")

    feedback = node("Custom", -460, 990, description="Minecraft feedback, enchantment glint, and fullbright overlays", code="""
        float3 Glow = float3(0.16, 0.006, 0.002) * Overlay.y + 0.12 * Overlay.x * (1.0 - Overlay.y);
        if (Mode > 4.5 && Mode < 5.5) {
            Glow += BaseColor * 0.85;
        } else if (Mode > 5.5) {
            Glow += BaseColor * (0.78 * step(0.98, min(Light.x, Light.y)));
        }
        [branch] if (Glint.x <= 0.0) return Glow;
        float2 PatternUV = UV * (PointSampleBlockAtlas > 0.5 ? 92.0 : 2.8);
        float Sweep = frac(dot(PatternUV, float2(1.0, 0.64)) - Seconds * 0.44);
        float Streak = pow(saturate(1.0 - abs(2.0 * Sweep - 1.0)), 3.2);
        return Glow + float3(0.11, 0.022, 0.23) * Glint.x * (0.09 + 0.72 * Streak);
    """, output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT3,
                    inputs=custom_inputs("BaseColor", "Mode", "Light", "Overlay", "Glint", "UV", "Seconds", "PointSampleBlockAtlas"))
    link(color, feedback, "BaseColor")
    link(mode_param, feedback, "Mode")
    link(light, feedback, "Light")
    link(overlay, feedback, "Overlay")
    link(glint, feedback, "Glint")
    link(uv, feedback, "UV")
    link(node("Time", -720, 1200), feedback, "Seconds")
    link(point_atlas, feedback, "PointSampleBlockAtlas")
    exposed_feedback = node("EyeAdaptationInverse", -180, 990)
    feedback_light_pin, feedback_alpha_pin = library.get_material_expression_input_names(exposed_feedback)
    link(feedback, exposed_feedback, feedback_light_pin)
    full_weight = node("Constant", -420, 770, r=1.0)
    link(full_weight, exposed_feedback, feedback_alpha_pin)
    feedback_add = node("Add", 110, 480)
    link(emission, feedback_add, "A")
    link(exposed_feedback, feedback_add, "B")
    emission = feedback_add
    if first_person:
        # Preserve model readability in a dark cave while the lit surface responds to the world.
        minimum = node("Multiply", -420, 670)
        link(color, minimum, "A")
        link(node("Constant", -690, 670, r=0.045), minimum, "B")
        exposed = node("EyeAdaptationInverse", -180, 670)
        light_value_pin, alpha_pin = library.get_material_expression_input_names(exposed)
        link(minimum, exposed, light_value_pin)
        link(full_weight, exposed, alpha_pin)
        combined = node("Add", 100, -150)
        link(emission, combined, "A")
        link(exposed, combined, "B")
        emission = combined
    if translucent and not first_person:
        transmission = camera_transmission(node)
        emission = attenuate(node, emission, transmission, 310, 480)
        color = attenuate(node, color, transmission, 290, -270)
    output(emission, unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    output(color, unreal.MaterialProperty.MP_BASE_COLOR)
    if text_surface:
        output(node("Constant", -80, -380, r=1.0), unreal.MaterialProperty.MP_ROUGHNESS)
        output(node("Constant", -80, -485, r=0.0), unreal.MaterialProperty.MP_SPECULAR)
    elif translucent:
        # Suppress noisy Lumen front-layer reflections on fullbright eye/emissive overlays.
        roughness = node("Custom", -80, -380, description="Roughness for translucent dynamic surfaces",
                         code="return Mode > 4.5 ? 1.0 : 0.84;",
                         output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT1,
                         inputs=custom_inputs("Mode"))
        specular = node("Custom", -80, -485, description="Specular for translucent dynamic surfaces",
                        code="return Mode > 4.5 ? 0.0 : 0.24;",
                        output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT1,
                        inputs=custom_inputs("Mode"))
        link(mode_param, roughness, "Mode")
        link(mode_param, specular, "Mode")
        output(roughness, unreal.MaterialProperty.MP_ROUGHNESS)
        output(specular, unreal.MaterialProperty.MP_SPECULAR)
    else:
        output(node("Constant", -80, -380, r=0.84), unreal.MaterialProperty.MP_ROUGHNESS)
        output(node("Constant", -80, -485, r=0.24), unreal.MaterialProperty.MP_SPECULAR)
    library.recompile_material(material)
    if not assets.save_loaded_asset(material, False):
        raise RuntimeError(f"Could not save {name}")
    unreal.log(f"MCUE_DYNAMIC_MATERIAL_SAVED {name}")


def build_unlit(name, blend_mode):
    path = f"/Game/Bridge/{name}"
    material = assets.load_asset(path) if assets.does_asset_exist(path) else tools.create_asset(
        name, "/Game/Bridge", unreal.Material, unreal.MaterialFactoryNew()
    )
    if not material:
        raise RuntimeError(f"Could not create {path}")
    library.delete_all_material_expressions(material)
    material.set_editor_property("blend_mode", blend_mode)
    material.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_UNLIT)
    material.set_editor_property("two_sided", True)
    if blend_mode == unreal.BlendMode.BLEND_MASKED:
        material.set_editor_property("opacity_mask_clip_value", 0.1)
    else:
        material.set_editor_property("use_translucency_vertex_fog", True)
        material.set_editor_property("compute_fog_per_pixel", True)

    def node(kind, x, y, **properties):
        expression = library.create_material_expression(material, getattr(unreal, f"MaterialExpression{kind}"), x, y)
        for key, value in properties.items():
            expression.set_editor_property(key, value)
        return expression

    texture = node("TextureObjectParameter", -1060, -400, parameter_name="DynamicTexture",
                   texture=unreal.load_asset("/Engine/EngineResources/WhiteSquareTexture"),
                   sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    uv = node("TextureCoordinate", -1060, -250)
    point_atlas = node("ScalarParameter", -1060, -120, parameter_name="PointSampleBlockAtlas")
    sample = node("Custom", -820, -340,
                  description="Minecraft dynamic texture sampling",
                  code=DYNAMIC_SAMPLE,
                  output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT4,
                  inputs=custom_inputs("Source", "UV", "PointSampleBlockAtlas"))
    link(texture, sample, "Source")
    link(uv, sample, "UV")
    link(point_atlas, sample, "PointSampleBlockAtlas")

    sample_rgb = node("ComponentMask", -590, -340, r=True, g=True, b=True, a=False)
    sample_alpha = node("ComponentMask", -590, -140, r=False, g=False, b=False, a=True)
    link(sample, sample_rgb)
    link(sample, sample_alpha)
    vertex = node("VertexColor", -700, 60)

    alpha = node("Multiply", -360, -40)
    link(sample_alpha, alpha, "A")
    link(vertex, alpha, "B", "A")

    additive = blend_mode == unreal.BlendMode.BLEND_ADDITIVE
    color_code = """
        float3 Base = RGB * pow(saturate(Tint), 2.2);
        return Base * Alpha;
    """ if additive else """
        return RGB * pow(saturate(Tint), 2.2);
    """
    color_inputs = custom_inputs("RGB", "Tint", "Alpha") if additive else custom_inputs("RGB", "Tint")
    color = node("Custom", -320, -310, description="Unlit dynamic color", code=color_code,
                 output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT3, inputs=color_inputs)
    link(sample_rgb, color, "RGB")
    link(vertex, color, "Tint")
    if additive:
        link(alpha, color, "Alpha")

    exposed = node("EyeAdaptationInverse", -40, -310)
    light_pin, alpha_pin = library.get_material_expression_input_names(exposed)
    link(color, exposed, light_pin)
    link(node("Constant", -260, -150, r=1.0), exposed, alpha_pin)
    if blend_mode in (unreal.BlendMode.BLEND_TRANSLUCENT, unreal.BlendMode.BLEND_ADDITIVE):
        exposed = attenuate(node, exposed, camera_transmission(node), 190, -310)
    output(exposed, unreal.MaterialProperty.MP_EMISSIVE_COLOR)

    if blend_mode == unreal.BlendMode.BLEND_MASKED:
        output(alpha, unreal.MaterialProperty.MP_OPACITY_MASK)
    elif blend_mode == unreal.BlendMode.BLEND_TRANSLUCENT:
        output(alpha, unreal.MaterialProperty.MP_OPACITY)

    library.recompile_material(material)
    if not assets.save_loaded_asset(material, False):
        raise RuntimeError(f"Could not save {name}")
    unreal.log(f"MCUE_DYNAMIC_MATERIAL_SAVED {name}")


if os.environ.get("MCUE_TRANSLUCENT_ONLY") == "1":
    build("M_McDynamicTranslucent", translucent=True)
    build_unlit("M_McDynamicAdditive", unreal.BlendMode.BLEND_ADDITIVE)
    build_unlit("M_McDynamicUnlitTranslucent", unreal.BlendMode.BLEND_TRANSLUCENT)
elif "-BridgeSubmergedItemMaterialOnly" not in unreal.SystemLibrary.get_command_line():
    build("M_McDynamicMasked", translucent=False)
    build("M_McDynamicTranslucent", translucent=True)
    build("M_McDynamicHandMasked", translucent=False, first_person=True)
    build("M_McDynamicHandTranslucent", translucent=True, first_person=True)
    build("M_McDynamicTextMasked", translucent=False, text_surface=True)
    build("M_McDynamicHandTextMasked", translucent=False, first_person=True, text_surface=True)
    build_unlit("M_McDynamicAdditive", unreal.BlendMode.BLEND_ADDITIVE)
    build_unlit("M_McDynamicUnlitMasked", unreal.BlendMode.BLEND_MASKED)
    build_unlit("M_McDynamicUnlitTranslucent", unreal.BlendMode.BLEND_TRANSLUCENT)
if os.environ.get("MCUE_TRANSLUCENT_ONLY") != "1":
    build("M_McDynamicSubmergedItem", translucent=False, submerged_item=True)
