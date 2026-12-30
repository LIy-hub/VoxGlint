"""Generate the materials shared by Minecraft's submitted particle geometry."""

from pathlib import Path
import sys

import unreal

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from create_terrain_materials import assets, custom_inputs, library, link, output, tools


def build(mode, blend, overlay):
    name = f"M_McParticle{mode}{'Overlay' if overlay else ''}"
    path = f"/Game/Bridge/{name}"
    material = assets.load_asset(path) if assets.does_asset_exist(path) else tools.create_asset(
        name, "/Game/Bridge", unreal.Material, unreal.MaterialFactoryNew()
    )
    if not material:
        raise RuntimeError(f"Could not create {path}")
    library.delete_all_material_expressions(material)
    masked = mode == "Masked" and not overlay
    material.set_editor_property("blend_mode", blend)
    # Additive effects and screen overlays have no physical diffuse surface.
    lit = not overlay and mode != "Additive"
    material.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_DEFAULT_LIT
                                 if lit else unreal.MaterialShadingModel.MSM_UNLIT)
    if lit and not masked:
        material.set_editor_property("translucency_lighting_mode",
                                     unreal.TranslucencyLightingMode.TLM_SURFACE_PER_PIXEL_LIGHTING)
    material.set_editor_property("two_sided", True)
    material.set_editor_property("disable_depth_test", overlay)
    material.set_editor_property("opacity_mask_clip_value", 0.1)

    def node(kind, x, y, **properties):
        expression = library.create_material_expression(material, getattr(unreal, f"MaterialExpression{kind}"), x, y)
        for key, value in properties.items():
            expression.set_editor_property(key, value)
        return expression

    def custom(x, y, description, code, output_type, **inputs):
        expression = node("Custom", x, y, description=description, code=code, output_type=output_type,
                          inputs=custom_inputs(*inputs))
        for key, value in inputs.items():
            link(value, expression, key)
        return expression

    texture = node("TextureObjectParameter", -1100, -360, parameter_name="DynamicTexture",
                   texture=unreal.load_asset("/Engine/EngineResources/WhiteSquareTexture"),
                   sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    point_atlas = node("ScalarParameter", -1100, -80, parameter_name="PointSampleBlockAtlas")
    sample = custom(-800, -360, "Particle texture at mip 0", """
        [branch] if (PointAtlas > 0.5)
            return Texture2DSampleLevel(Source, GlobalPointClampedSampler, UV, 0);
        return Texture2DSampleLevel(Source, SourceSampler, UV, 0);
    """, unreal.CustomMaterialOutputType.CMOT_FLOAT4, Source=texture,
        UV=node("TextureCoordinate", -1100, -200), PointAtlas=point_atlas)

    vertex = node("VertexColor", -800, -50)
    alpha = node("ComponentMask", -570, -255, r=False, g=False, b=False, a=True)
    link(sample, alpha)
    opacity = node("Multiply", -365, -250)
    link(alpha, opacity, "A")
    link(vertex, opacity, "B", "A")
    if masked:
        output(opacity, unreal.MaterialProperty.MP_OPACITY_MASK)
    else:
        params = {"Alpha": opacity}
        formula = "return Alpha;"
        if mode == "Masked":
            formula = "return 1.0;"
        elif mode == "Additive":
            params["UsesAlpha"] = node("ScalarParameter", -365, -410, parameter_name="AdditiveUsesAlpha",
                                       default_value=1.0)
            formula = "return lerp(1.0, Alpha, UsesAlpha);"
        opacity = custom(-145, -250, "Particle coverage", f"clip(Alpha - 0.1); {formula}",
                         unreal.CustomMaterialOutputType.CMOT_FLOAT1, **params)
        output(opacity, unreal.MaterialProperty.MP_OPACITY)

    rgb = node("ComponentMask", -570, -440, r=True, g=True, b=True, a=False)
    link(sample, rgb)
    color = custom(-260, 80, "Linear particle albedo", """
        return RGB * pow(saturate(Tint), 2.2);
    """, unreal.CustomMaterialOutputType.CMOT_FLOAT3, RGB=rgb, Tint=vertex)
    emission = color
    if lit:
        # UV3.x is the per-vertex emission weight (the foil byte on non-particle meshes).
        weight = node("TextureCoordinate", -800, 260, coordinate_index=3)
        diffuse = custom(40, 80, "Receive scene lighting", "return Color * (1.0 - Weight.x);",
                         unreal.CustomMaterialOutputType.CMOT_FLOAT3, Color=color, Weight=weight)
        output(diffuse, unreal.MaterialProperty.MP_BASE_COLOR)
        if not masked:
            # Forward translucency can receive unoccluded sky irradiance indoors.
            # Occlude only indirect fill, leaving UE direct lights and shadows intact.
            occlusion = custom(40, 610, "Translucent sky visibility", """
                return saturate(max(Light.y, Light.x) * 2.0);
            """, unreal.CustomMaterialOutputType.CMOT_FLOAT1,
                Light=node("TextureCoordinate", -260, 610, coordinate_index=1))
            output(occlusion, unreal.MaterialProperty.MP_AMBIENT_OCCLUSION)
        output(node("Constant", 40, 390, r=0.0), unreal.MaterialProperty.MP_SPECULAR)
        output(node("Constant", 40, 490, r=1.0), unreal.MaterialProperty.MP_ROUGHNESS)
        emission = custom(40, 250, "Intrinsic particle emission", "return Color * Weight.x;",
                          unreal.CustomMaterialOutputType.CMOT_FLOAT3, Color=color, Weight=weight)
    # Only intrinsic emission is exposure compensated. Ordinary sprites emit zero.
    exposed = node("EyeAdaptationInverse", 105, 0)
    light_value_pin, alpha_pin = library.get_material_expression_input_names(exposed)
    link(emission, exposed, light_value_pin)
    link(node("Constant", -125, 320, r=1.0), exposed, alpha_pin)
    output(exposed, unreal.MaterialProperty.MP_EMISSIVE_COLOR)

    library.recompile_material(material)
    if not assets.save_loaded_asset(material, False):
        raise RuntimeError(f"Could not save {path}")
    unreal.log(f"MCUE_PARTICLE_MATERIAL_SAVED {name}")


for overlay in (False, True):
    for mode, blend in (
        ("Masked", unreal.BlendMode.BLEND_TRANSLUCENT if overlay else unreal.BlendMode.BLEND_MASKED),
        ("Alpha", unreal.BlendMode.BLEND_TRANSLUCENT),
        ("Additive", unreal.BlendMode.BLEND_ADDITIVE),
        ("Premultiplied", unreal.BlendMode.BLEND_ALPHA_COMPOSITE),
    ):
        build(mode, blend, overlay)
