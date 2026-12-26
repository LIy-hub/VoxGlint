"""Assemble the locally licensed Fab V10 weather assets used by VoxGlint."""

import unreal


MATERIALS = unreal.MaterialEditingLibrary
ASSETS = unreal.get_editor_subsystem(unreal.EditorAssetSubsystem)
ROOT = "/Game/UltraDynamicSky"
OUTPUT = ROOT + "/VoxGlint"
WEATHER = ROOT + "/Materials/Weather"


def require_asset(path, asset_type):
    asset = ASSETS.load_asset(path)
    if not isinstance(asset, asset_type):
        raise RuntimeError(f"Missing or incompatible Fab V10 asset {path}")
    return asset


def duplicate(source, name, asset_type):
    require_asset(source, asset_type)
    output = f"{OUTPUT}/{name}"
    existing = ASSETS.does_asset_exist(output)
    asset = require_asset(output, asset_type) if existing else ASSETS.duplicate_asset(source, output)
    if not isinstance(asset, asset_type):
        raise RuntimeError(f"Could not assemble {output}")
    return asset, not existing


def save(asset):
    if not ASSETS.save_loaded_asset(asset, only_if_is_dirty=False):
        raise RuntimeError(f"Could not save {asset.get_path_name()}")


def expression(material, cls, x, y, **properties):
    node = MATERIALS.create_material_expression(material, cls, x, y)
    if node is None:
        raise RuntimeError(f"Could not create {cls} on {material.get_path_name()}")
    node.set_editor_properties(properties)
    return node


def link(source, output, target, pin):
    if not MATERIALS.connect_material_expressions(source, output, target, pin):
        raise RuntimeError(f"Could not connect {source.get_name()}.{output} to {target.get_name()}.{pin}")


def connect_property(expression_node, output, prop):
    if not MATERIALS.connect_material_property(expression_node, output, prop):
        raise RuntimeError(f"Could not connect {expression_node.get_name()}.{output} to {prop}")


def custom(material, x, y, description, output_type, code, **inputs):
    pins = []
    for name in inputs:
        pin = unreal.CustomInput()
        pin.set_editor_property("input_name", name)
        pins.append(pin)
    node = expression(material, unreal.MaterialExpressionCustom, x, y, description=description,
                      output_type=output_type, code=code, inputs=pins)
    for name, source in inputs.items():
        link(source, "", node, name)
    return node


def vector(material, name, x, y):
    return expression(material, unreal.MaterialExpressionVectorParameter, x, y, parameter_name=name,
                      default_value=unreal.LinearColor(0, 0, 0, 0))


def scalar(material, name, value, x, y):
    return expression(material, unreal.MaterialExpressionScalarParameter, x, y, parameter_name=name,
                      default_value=value)


def mask_output(material, visibility, prop):
    original = MATERIALS.get_material_property_input_node(material, prop)
    if original is None:
        return False
    output = MATERIALS.get_material_property_input_node_output_name(material, prop)
    if prop == unreal.MaterialProperty.MP_REFRACTION:
        masked = expression(material, unreal.MaterialExpressionLinearInterpolate, 1180, 1030, const_a=1.0)
        link(original, output, masked, "B")
        link(visibility, "", masked, "Alpha")
    else:
        masked = expression(material, unreal.MaterialExpressionMultiply, 1180,
                            850 if prop == unreal.MaterialProperty.MP_OPACITY else 940)
        link(original, output, masked, "A")
        link(visibility, "", masked, "B")
    connect_property(masked, "", prop)
    return True


def grid_material(source_name, output_name, type_code=None):
    material, created = duplicate(f"{WEATHER}/{source_name}", output_name, unreal.Material)
    if not created:
        if "VoxGlintPrecipGrid" not in map(str, MATERIALS.get_texture_parameter_names(material)):
            raise RuntimeError(f"Incomplete VoxGlint grid material at {material.get_path_name()}")
        return material

    grid = expression(material, unreal.MaterialExpressionTextureObjectParameter, 380, 840,
                      parameter_name="VoxGlintPrecipGrid", texture=unreal.load_asset("/Engine/EngineResources/DefaultTexture"),
                      sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR)
    mapping = vector(material, "VoxGlintGridMapping", 380, 1030)
    origin_low = vector(material, "VoxGlintGridOriginLow", 380, 1210)
    type_mask = "1.0f" if type_code is None else f"(abs(Column.g - {type_code:.1f}f) < 0.1f)"
    visibility = custom(material, 780, 840, "Exact Minecraft column top and precipitation type",
                        unreal.CustomMaterialOutputType.CMOT_FLOAT1, f"""
    if (Mapping.z <= 0.0f) return 0.0f;
    const FDFVector3 World = WSToDF(GetWorldPosition_NoMaterialOffsets(Parameters));
    const FDFVector3 Origin = MakeDFVector3(float3(Mapping.xy, 0.0f), float3(OriginLow.xy, 0.0f));
    const float3 Relative = DFSubtractDemote(World, Origin);
    const float2 Cell = floor(float2(-Relative.y, Relative.x) * 0.01f);
    const float2 UV = (Cell + 0.5f) * Mapping.z;
    if (any(UV < 0.0f) || any(UV >= 1.0f)) return 0.0f;
    const float3 Column = Texture2DSampleLevel(Grid, GridSampler, UV, 0).rgb;
    // In the valid FP16 range the rounding error is below half of a block.
    const float TopCm = round(Column.r * 0.01f) * 100.0f;
    return (Column.b >= 0.5f) * {type_mask} * step(TopCm, Relative.z);
    """, Grid=grid, Mapping=mapping, OriginLow=origin_low)
    props = unreal.MaterialProperty
    if not mask_output(material, visibility, props.MP_OPACITY):
        raise RuntimeError(f"No opacity input on {material.get_path_name()}")
    mask_output(material, visibility, props.MP_EMISSIVE_COLOR)
    mask_output(material, visibility, props.MP_REFRACTION)
    MATERIALS.recompile_material(material)
    save(material)
    return material


def aim_rain_streaks(material):
    masks = [node for node in MATERIALS.get_material_expressions(material)
             if isinstance(node, unreal.MaterialExpressionCustom) and
             node.get_editor_property("description") == "Exact Minecraft column top and precipitation type"]
    if len(masks) != 1:
        raise RuntimeError(f"Unexpected height mask on {material.get_path_name()}")
    mask = masks[0]
    previous = mask.get_editor_property("code")
    displaced = previous.replace("GetWorldPosition_NoMaterialOffsets(Parameters)", "GetWorldPosition(Parameters)")
    prop = unreal.MaterialProperty.MP_WORLD_POSITION_OFFSET
    if "VoxGlintRainSlope" in map(str, MATERIALS.get_vector_parameter_names(material)):
        if previous != displaced or not MATERIALS.get_material_property_input_node(material, prop):
            raise RuntimeError(f"Incomplete rain streak displacement on {material.get_path_name()}")
        return
    uv = expression(material, unreal.MaterialExpressionTextureCoordinate, 390, 1390)
    size = expression(material, unreal.MaterialExpressionParticleSize, 390, 1530)
    slope = vector(material, "VoxGlintRainSlope", 390, 1670)
    tilt = custom(material, 780, 1480, "Shear rain streaks along their world velocity",
                  unreal.CustomMaterialOutputType.CMOT_FLOAT3,
                  "return float3(Slope.xy * (UV.y - 0.5) * Size.y, 0.0);", UV=uv, Size=size, Slope=slope)
    original = MATERIALS.get_material_property_input_node(material, prop)
    if original:
        original_output = MATERIALS.get_material_property_input_node_output_name(material, prop)
        total = expression(material, unreal.MaterialExpressionAdd, 1080, 1460)
        link(original, original_output, total, "A")
        link(tilt, "", total, "B")
        tilt = total
    connect_property(tilt, "", prop)
    # Apply the height map to the displaced pixel so the longer sprite cannot cross a roof.
    mask.set_editor_property("code", displaced)
    MATERIALS.recompile_material(material)
    save(material)


def rainbow_material():
    gradient = require_asset(f"{ROOT}/Textures/Weather/Rainbow_gradient", unreal.Texture2D)
    material, created = duplicate(f"{WEATHER}/Rainbow_Mat", "M_VoxGlintUdwRainbow", unreal.Material)
    if not created:
        if "VoxGlintAntisolar" not in map(str, MATERIALS.get_vector_parameter_names(material)):
            raise RuntimeError(f"Incomplete VoxGlint rainbow material at {material.get_path_name()}")
        if (material.get_editor_property("material_domain") == unreal.MaterialDomain.MD_POST_PROCESS and
                ASSETS.get_metadata_tag(material, "VoxGlintRainbowLayout") == "2"):
            return

    MATERIALS.delete_all_material_expressions(material)
    material.set_editor_properties({
        "material_domain": unreal.MaterialDomain.MD_POST_PROCESS,
        "blendable_location": unreal.BlendableLocation.BL_SCENE_COLOR_AFTER_TONEMAPPING,
        "blendable_priority": 4,
    })
    color = expression(material, unreal.MaterialExpressionSceneTexture, 280, 820,
                       scene_texture_id=unreal.SceneTextureId.PPI_POST_PROCESS_INPUT0)
    depth = expression(material, unreal.MaterialExpressionSceneTexture, 280, 925,
                       scene_texture_id=unreal.SceneTextureId.PPI_SCENE_DEPTH)
    antisolar = vector(material, "VoxGlintAntisolar", 280, 1010)
    opacity = scalar(material, "VoxGlintRainbowOpacity", 0.0, 280, 1190)
    spectrum = expression(material, unreal.MaterialExpressionTextureObject, 280, 1360, texture=gradient,
                          sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    sample = custom(material, 650, 820, "Primary rainbow and foreground depth from the antisolar axis",
                    unreal.CustomMaterialOutputType.CMOT_FLOAT3, """
    #if PIXELSHADER && POST_PROCESS_MATERIAL
    if (Visibility <= 0.0f) return Scene.rgb;
    const float2 UV = GetViewportUV(Parameters);
    const float4 Clip = float4(UV * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.5f, 1.0f);
    const float4 World = mul(Clip, ResolvedView.ClipToTranslatedWorld);
    const float3 View = normalize(World.xyz - ResolvedView.TranslatedWorldCameraOrigin * World.w);
    const float CosAngle = dot(View, Antisolar.xyz);
    // Violet is the inner edge. Fab's cooked spectrum is red at low texture V.
    const float U = (0.778246 - CosAngle) / (0.778246 - 0.736097);
    if (U <= 0.0f || U >= 1.0f || View.z <= 0.0f) return Scene.rgb;
    const float Forward = max(dot(View, ResolvedView.ViewForward), 0.1f);
    const float BehindDroplets = smoothstep(130000.0f, 180000.0f, Depth.r / Forward);
    const float4 Color = Texture2DSampleLevel(Gradient, GradientSampler, float2(0.5f, 1.0f - U), 0);
    const float Fade = 0.32f * Color.a * Visibility * BehindDroplets * smoothstep(0.0f, 0.022f, View.z);
    return Scene.rgb + (1.0f - saturate(Scene.rgb)) * Color.rgb * Fade;
    #else
    return Scene.rgb;
    #endif
    """, Scene=color, Depth=depth, Antisolar=antisolar, Gradient=spectrum, Visibility=opacity)
    connect_property(sample, "", unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MATERIALS.recompile_material(material)
    ASSETS.set_metadata_tag(material, "VoxGlintRainbowLayout", "2")
    save(material)


def install():
    if not ASSETS.does_directory_exist(OUTPUT):
        ASSETS.make_directory(OUTPUT)
    rain = grid_material("Rain_ParticleMat", "M_VoxGlintUdwRainGrid", 0.5)
    aim_rain_streaks(rain)
    grid_material("Snow_ParticleMat", "M_VoxGlintUdwSnowGrid", 1.0)
    grid_material("Dust_ParticleMat", "M_VoxGlintUdwDustGrid", 0.0)
    grid_material("Wind_Debris", "M_VoxGlintUdwDebrisGrid")
    drip = grid_material("Rain_ParticleMat", "M_VoxGlintUdwDripGrid")
    splash = grid_material("Splash_ParticleMat_Refractive", "M_VoxGlintUdwSplashGrid", 0.5)
    droplet = grid_material("Splash_Droplet_Particle_Refractive", "M_VoxGlintUdwSplashDropletGrid", 0.5)
    rainbow_material()
    for source, output in (("Rain", "Rain"), ("Snow", "Snow"), ("Dust", "Dust"),
                           ("Wind_Debris", "Debris"), ("Lightning_Strike", "Lightning"),
                           ("Obscured_Lightning", "SheetLightning")):
        system, created = duplicate(f"{ROOT}/Particles/{source}", f"NS_VoxGlintUdw{output}", unreal.NiagaraSystem)
        if created:
            save(system)
    if not unreal.VoxGlintFabWeatherAssets.build_surface_systems(drip, splash, droplet):
        raise RuntimeError("Could not assemble the grid-aware UDW surface Niagara systems. See the UE log.")
    unreal.log("VoxGlint Fab weather particles and rainbow are ready")


if __name__ == "__main__":
    install()
