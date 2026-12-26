"""UE Editor Python commandlet. Only writes to the ignored local Fab override folder."""
import importlib
import os
import sys
from pathlib import Path

import unreal as u

ROOT = "/Game/UltraDynamicSky"
OUTPUT = ROOT + "/VoxGlint/"
LIB = u.MaterialEditingLibrary
ASSETS = u.get_editor_subsystem(u.EditorAssetSubsystem)
FX = {
    "Screen_Droplets": "M_VoxGlintScreenDroplets",
    "Screen_Frost": "M_VoxGlintScreenFrost",
    "Post_Process_Wind_Fog": "M_VoxGlintWindFog",
}


def node(mat, kind, x, y, **props):
    result = LIB.create_material_expression(mat, kind, x, y)
    if not result:
        raise RuntimeError(f"Cannot create {kind} in {mat}")
    result.set_editor_properties(props)
    return result


def link(src, dst, slot, output=""):
    if not LIB.connect_material_expressions(src, output, dst, slot):
        raise RuntimeError(f"Cannot connect {src}.{output} -> {dst}.{slot}")


def connect_output(src, mat, prop):
    if not LIB.connect_material_property(src, "", prop):
        raise RuntimeError(f"Cannot connect {src} to {prop}")


def derive(source, name, domain, prop, build):
    target = OUTPUT + name
    if ASSETS.does_asset_exist(target):
        mat = ASSETS.load_asset(target)
        if not isinstance(mat, u.Material) or "VoxWeatherWeight" not in map(str, LIB.get_scalar_parameter_names(mat)):
            raise RuntimeError(f"Unexpected material in local override folder {target}")
        if build is volume:
            upgrade_mist(mat, prop)
        return
    if not ASSETS.does_asset_exist(source):
        raise RuntimeError("Missing Fab V10 material " + source)
    mat = ASSETS.duplicate_asset(source, target)
    if not isinstance(mat, u.Material) or mat.get_editor_property("material_domain") != domain:
        raise RuntimeError("Unexpected material type " + source)
    original = LIB.get_material_property_input_node(mat, prop)
    if not original:
        raise RuntimeError("No input for " + str(prop))
    pin = LIB.get_material_property_input_node_output_name(mat, prop)
    weight = node(mat, u.MaterialExpressionScalarParameter, 350, 490, parameter_name="VoxWeatherWeight", default_value=0.)
    build(mat, original, pin, weight, prop)
    LIB.recompile_material(mat)
    if not ASSETS.save_loaded_asset(mat, only_if_is_dirty=False):
        raise RuntimeError("Failed to save " + target)


def screen(mat, original, pin, weight, prop):
    # The vendor effects disable UE parameter blending. Always lerp the actual pixels,
    # keeping the incoming scene untouched at zero weight, even across hard camera cuts.
    mat.set_editor_property("blendable_location", u.BlendableLocation.BL_SCENE_COLOR_BEFORE_BLOOM)
    scene = node(mat, u.MaterialExpressionSceneTexture, 350, 220,
                 scene_texture_id=u.SceneTextureId.PPI_POST_PROCESS_INPUT0)
    rgb = node(mat, u.MaterialExpressionComponentMask, 560, 220, r=True, g=True, b=True, a=False)
    link(scene, rgb, "")
    effect = node(mat, u.MaterialExpressionComponentMask, 560, 370, r=True, g=True, b=True, a=False)
    link(original, effect, "", pin)
    if mat.get_name() == FX["Post_Process_Wind_Fog"]:
        depth = node(mat, u.MaterialExpressionSceneDepth, 200, 650)
        gate = node(mat, u.MaterialExpressionSmoothStep, 420, 650, const_min=80., const_max=700.)
        link(depth, gate, "Value")
        product = node(mat, u.MaterialExpressionMultiply, 610, 520)
        link(weight, product, "A")
        link(gate, product, "B")
        weight = product
    lerp = node(mat, u.MaterialExpressionLinearInterpolate, 820, 270)
    link(rgb, lerp, "A")
    link(effect, lerp, "B")
    link(weight, lerp, "Alpha")
    connect_output(lerp, mat, prop)


MIST_CODE = """
    if (OriginHi.z <= 0 || Amount <= 0) return 0;
    FDFVector3 World = WSToDF(GetWorldPosition_NoMaterialOffsets(Parameters));
    FDFVector3 Base = MakeDFVector3(float3(OriginHi.xy,0), float3(OriginLo.xy,0));
    float3 P = DFSubtractDemote(World,Base);
    float2 uv = (floor(float2(-P.y,P.x)*0.01)+0.5)*OriginHi.z;
    if (any(uv<0) || any(uv>=1)) return 0;
    float3 col = Texture2DSampleLevel(Grid,GridSampler,uv,0).rgb;
    float h = P.z - round(col.x*0.01)*100.0;
    float rangeFade = 1.0 - smoothstep(8200,11000,length(DFSubtractDemote(World, WSToDF(GetWorldCameraOrigin(Parameters)))));
    // The two base phases advect at the same world speed, without inheriting grid snaps.
    float2 p = (P.xy + Travel.xy) * (6.28318530718 / 32768.0);
    float bank = sin(dot(p,float2(6,11)) + 0.75 * sin(dot(p,float2(9,-3))));
    float ribbon = sin(dot(p,float2(13,-21)) + 1.2 * bank + saturate(h/850.0));
    float density = 0.88 + 0.30 * bank + (0.11 + 0.09 * Travel.z) * ribbon;
    float ground = exp2(-max(h,0)*OriginLo.z * (1.10 - 0.35 * bank));
    return step(0.5,col.b)*smoothstep(0,95,h)*ground*rangeFade*Amount*density;
"""


def mist_travel(mat, mask):
    travel = node(mat, u.MaterialExpressionVectorParameter, 120, 1310, parameter_name="VoxMistTravel")
    link(travel, mask, "Travel")


def upgrade_mist(mat, prop):
    product = LIB.get_material_property_input_node(mat, prop)
    masks = [n for n in LIB.get_inputs_for_material_expression(mat, product)
             if isinstance(n, u.MaterialExpressionCustom)
             and n.get_editor_property("description") == "Local ground mist above known, exposed voxel columns"]
    if len(masks) != 1:
        raise RuntimeError("Unexpected local ground mist graph")
    mask = masks[0]
    inputs = list(mask.get_editor_property("inputs"))
    legacy = not any(str(arg.get_editor_property("input_name")) == "Travel" for arg in inputs)
    if not legacy and mask.get_editor_property("code") == MIST_CODE:
        return
    if legacy:
        arg = u.CustomInput()
        arg.set_editor_property("input_name", "Travel")
        mask.set_editor_property("inputs", inputs + [arg])
        mist_travel(mat, mask)
    mask.set_editor_property("code", MIST_CODE)
    LIB.recompile_material(mat)
    if not ASSETS.save_loaded_asset(mat, only_if_is_dirty=False):
        raise RuntimeError("Failed to upgrade ground mist")


def volume(mat, original, pin, weight, prop):
    grid = node(mat, u.MaterialExpressionTextureObjectParameter, 120, 800, parameter_name="VoxGrid",
                texture=u.load_asset("/Engine/EngineResources/DefaultTexture"),
                sampler_type=u.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR)
    hi = node(mat, u.MaterialExpressionVectorParameter, 120, 980, parameter_name="VoxOriginHigh")
    lo = node(mat, u.MaterialExpressionVectorParameter, 120, 1130, parameter_name="VoxOriginLow")
    inputs = []
    for name in ("Grid", "OriginHi", "OriginLo", "Amount", "Travel"):
        arg = u.CustomInput()
        arg.set_editor_property("input_name", name)
        inputs.append(arg)
    mask = node(mat, u.MaterialExpressionCustom, 600, 800, inputs=inputs,
                description="Local ground mist above known, exposed voxel columns",
                output_type=u.CustomMaterialOutputType.CMOT_FLOAT1, code=MIST_CODE)
    mist_travel(mat, mask)
    for src, name in zip((grid, hi, lo, weight), ("Grid", "OriginHi", "OriginLo", "Amount")):
        link(src, mask, name)
    product = node(mat, u.MaterialExpressionMultiply, 900, 780)
    link(original, product, "A", pin)
    link(mask, product, "B")
    connect_output(product, mat, prop)


def install_effects():
    for source, target in FX.items():
        derive(ROOT + "/Materials/Weather/" + source, target, u.MaterialDomain.MD_POST_PROCESS,
               u.MaterialProperty.MP_EMISSIVE_COLOR, screen)
    derive(ROOT + "/Materials/Global_Volumetric_Fog", "M_VoxGlintVolumetricFog",
           u.MaterialDomain.MD_VOLUME, u.MaterialProperty.MP_SUBSURFACE_COLOR, volume)
    u.log("VoxGlint weather effects ready")


def install():
    sys.path.insert(0, str(Path(u.Paths.convert_relative_path_to_full(u.Paths.project_dir())) / "Scripts"))
    install_effects()
    if os.environ.get("MCUE_FAB_EFFECTS_ONLY") != "1":
        for module in ("install_fab_weather_materials", "install_fab_clouds"):
            importlib.import_module(module).install()
        u.log("VoxGlint local Fab suite ready")


if __name__ == "__main__":
    install()
