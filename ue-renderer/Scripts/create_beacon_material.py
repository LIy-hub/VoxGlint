"""Generate the unlit core and halo material for the beacon beam stream."""

from pathlib import Path
import sys

import unreal

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from create_terrain_materials import assets, custom_inputs, library, link, output, tools


name = "M_McBeaconBeam"
path = f"/Game/Bridge/{name}"
material = assets.load_asset(path) if assets.does_asset_exist(path) else tools.create_asset(
    name, "/Game/Bridge", unreal.Material, unreal.MaterialFactoryNew()
)
if not material:
    raise RuntimeError(f"Could not create {path}")
library.delete_all_material_expressions(material)
material.set_editor_property("blend_mode", unreal.BlendMode.BLEND_TRANSLUCENT)
material.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_UNLIT)
material.set_editor_property("two_sided", True)
material.set_editor_property("use_translucency_vertex_fog", True)
material.set_editor_property("compute_fog_per_pixel", True)
material.set_editor_property("max_world_position_offset_displacement", 400.0)


def node(kind, x, y, **properties):
    expression = library.create_material_expression(material, getattr(unreal, f"MaterialExpression{kind}"), x, y)
    for key, value in properties.items():
        expression.set_editor_property(key, value)
    return expression


vertex = node("VertexColor", -790, -240)
uv = node("TextureCoordinate", -790, -90)
offset = node("TextureCoordinate", -790, 85, coordinate_index=1)
time = node("ScalarParameter", -790, 270, parameter_name="BeamTime")
relative = node("Subtract", -580, 500)
link(node("CameraPositionWS", -810, 470), relative, "A")
link(node("ObjectPositionWS", -810, 560), relative, "B")
horizontal = node("ComponentMask", -385, 500, r=True, g=True, b=False, a=False)
link(relative, horizontal)
distance = node("Length", -195, 500)
link(horizontal, distance)

animated = node("Custom", 30, 160, description="Beacon rotation and distant beam width", code="""
    float Angle = frac(Seconds * 0.5) * 1.5707963 - 0.78539816;
    float S, C;
    sincos(Angle, S, C);
    float2 Rotated = float2(C * Offset.x - S * Offset.y, S * Offset.x + C * Offset.y);
    float Scale = clamp(DistanceCm / 9600.0, 1.0, 10.666667);
    return float3(Scale * lerp(Offset, Rotated, step(0.5, Alpha)) - Offset, 0.0);
""", output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT3,
    inputs=custom_inputs("Offset", "Alpha", "Seconds", "DistanceCm"))
link(offset, animated, "Offset")
link(vertex, animated, "Alpha", "A")
link(time, animated, "Seconds")
link(distance, animated, "DistanceCm")
output(animated, unreal.MaterialProperty.MP_WORLD_POSITION_OFFSET)

emission = node("Custom", -150, -235, description="Colored emissive core and scrolling halo", code="""
    float Ripple = 0.91 + 0.09 * cos(6.2831853 * (UV.y * 0.33 - frac(Seconds * 0.5)));
    float3 LinearTint = pow(saturate(Tint), 2.2);
    return LinearTint * lerp(0.6, 1.55, step(0.5, Alpha)) * Ripple;
""", output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT3,
    inputs=custom_inputs("Tint", "Alpha", "UV", "Seconds"))
link(vertex, emission, "Tint")
link(vertex, emission, "Alpha", "A")
link(uv, emission, "UV")
link(time, emission, "Seconds")
exposed = node("EyeAdaptationInverse", 155, -235)
light_pin, alpha_pin = library.get_material_expression_input_names(exposed)
link(emission, exposed, light_pin)
link(node("Constant", -10, -45, r=1.0), exposed, alpha_pin)
output(exposed, unreal.MaterialProperty.MP_EMISSIVE_COLOR)
if not library.connect_material_property(vertex, "A", unreal.MaterialProperty.MP_OPACITY):
    raise RuntimeError(f"Could not connect opacity for {name}")
library.recompile_material(material)
if not assets.save_loaded_asset(material, False):
    raise RuntimeError(f"Could not save {name}")
unreal.log(f"MCUE_BEACON_MATERIAL_SAVED {name}")
