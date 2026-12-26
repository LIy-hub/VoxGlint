"""Assemble VoxGlint's optional cloud materials from the local Fab V10 install."""

import unreal


ROOT = "/Game/UltraDynamicSky"
OUTPUT = f"{ROOT}/VoxGlint"
VENDOR = f"{ROOT}/Materials"
INSTANCES = f"{VENDOR}/Material_Instances"
INCLUDE = "/MinecraftUEViewer/Private/McVoxGlintUdsCloud.ush"
LIB = unreal.MaterialEditingLibrary
EMISSIVE = unreal.MaterialProperty.MP_EMISSIVE_COLOR
EXTINCTION = unreal.MaterialProperty.MP_SUBSURFACE_COLOR
ALBEDO = unreal.MaterialProperty.MP_BASE_COLOR
CLOUD_EMISSION = "VoxGlint cloud emission"
CLOUD_EXTINCTION = "VoxGlint cloud extinction"
FOG_WEIGHT = "VoxGlintInCloudWeight"
LAYER_PROFILE_DESCRIPTION = "VoxGlint two-layer altitude profile"
LAYER_PROFILE_CODE = """
const float h = saturate(Height);
const float lower = smoothstep(0.0, 0.075, h) * (1.0 - smoothstep(0.32, 0.50, h));
const float upper = smoothstep(0.68, 0.76, h) * (1.0 - smoothstep(0.88, 0.98, h));
const float high = smoothstep(0.56, 0.70, h);
Coverage = lower + 0.35 * upper;
Independent = 0.40 * upper;
Extinction = lower + 0.24 * upper;
FormationOffset = 0.0;
MipOffset = 0.0;
Painted = 0.0;
FormationScale = 1.0;
return lerp(saturate(h / 0.50), saturate((h - 0.68) / 0.30), high);
"""
EXTINCTION_CODE = "return Density * McUdsCloudFade(Parameters, Fade, TraceKm);"
EMISSION_CODE = """
return McUdsCloudEmission(Parameters, VendorEmission, Density, Albedo, Height, Fade,
    TraceKm, NightAmbient, SH0, SHX, SHY, SHZ, SHStrength, SHCeiling, Moon, StrikeHigh, StrikeLow);
"""

# Dependants precede their parents and functions. Keep these package names stable
# for runtime soft references.
GENERATED_CLOUDS = (
    "MI_VoxGlintUdsClouds_2L", "MI_VoxGlintUdsClouds",
    "MI_VoxGlintUdsCloudFog_2L", "MI_VoxGlintUdsCloudFog",
    "M_VoxGlintUdsClouds", "M_VoxGlintUdsCloudFog",
    "MF_VoxGlintUdsCloudExtinction",  # Remove the obsolete package on upgrade.
    "MF_VoxGlintUdsCloudDensity", "MF_VoxGlintUdsCloudLayerMap",
)


def get_asset(assets, path, asset_class):
    asset = assets.load_asset(path) if assets.does_asset_exist(path) else None
    if not isinstance(asset, asset_class):
        raise RuntimeError(f"Expected {asset_class.__name__} at {path}")
    return asset


def rebuild_cloud_packages(assets):
    for name in GENERATED_CLOUDS:
        path = f"{OUTPUT}/{name}"
        if assets.does_asset_exist(path) and not assets.delete_asset(path):
            raise RuntimeError(f"Could not remove the generated package {path}")


def derive(assets, source, name, asset_class):
    path = f"{OUTPUT}/{name}"
    asset = assets.duplicate_asset(source.get_path_name(), path)
    if not isinstance(asset, asset_class):
        raise RuntimeError(f"Could not duplicate {source.get_path_name()} to {path}")
    return asset


def save(assets, asset):
    if not assets.save_loaded_asset(asset, only_if_is_dirty=True):
        raise RuntimeError(f"Could not save {asset.get_path_name()}")


def property_source(material, prop):
    node = LIB.get_material_property_input_node(material, prop)
    if node is None:
        raise RuntimeError(f"{material.get_path_name()} has no input for {prop}")
    return node, LIB.get_material_property_input_node_output_name(material, prop)


def connect(source, target, target_pin):
    if not LIB.connect_material_expressions(source[0], source[1], target, target_pin):
        raise RuntimeError(f"Could not connect {source[0].get_name()} to {target.get_name()}.{target_pin}")


def output(source, prop):
    if not LIB.connect_material_property(source, "", prop):
        raise RuntimeError(f"Could not connect {source.get_name()} to {prop}")


def parameter(material, name, value, x, y):
    if isinstance(value, tuple):
        node = LIB.create_material_expression(material, unreal.MaterialExpressionVectorParameter, x, y)
        default_value = unreal.LinearColor(*value)
    else:
        node = LIB.create_material_expression(material, unreal.MaterialExpressionScalarParameter, x, y)
        default_value = value
    node.set_editor_properties({"parameter_name": name, "default_value": default_value})
    return node


def custom(material, title, code, x, y, inputs):
    node = LIB.create_material_expression(material, unreal.MaterialExpressionCustom, x, y)
    pins = []
    for name in inputs:
        pin = unreal.CustomInput()
        pin.set_editor_property("input_name", name)
        pins.append(pin)
    node.set_editor_properties({
        "description": title,
        "output_type": unreal.CustomMaterialOutputType.CMOT_FLOAT3,
        "code": code,
        "include_file_paths": [INCLUDE],
        "inputs": pins,
    })
    for name, source in inputs.items():
        connect(source, node, name)
    return node


def volume_inputs(material):
    emission_src = property_source(material, EMISSIVE)
    density_src = property_source(material, EXTINCTION)
    albedo_src = property_source(material, ALBEDO)
    fade = parameter(material, "VoxGlintCloudFade", 1.0, 1200, 750)
    trace = parameter(material, "VoxGlintCloudTraceKm", 90.0, 1200, 860)
    cloud_sample = LIB.create_material_expression(material, unreal.MaterialExpressionCloudSampleAttribute, 1200, 970)
    terms = {
        "VendorEmission": emission_src,
        "Density": density_src,
        "Albedo": albedo_src,
        "Height": (cloud_sample, "NormAltitudeInLayer"),
        "Fade": (fade, ""),
        "TraceKm": (trace, ""),
    }
    material_inputs = (
        ("NightAmbient", "VoxGlintCloudNightAmbient", 0.0, ""),
        ("SH0", "VoxGlintCloudSH0", (0.0, 0.0, 0.0, 0.0), "RGB"),
        ("SHX", "VoxGlintCloudSHX", (0.0, 0.0, 0.0, 0.0), "RGB"),
        ("SHY", "VoxGlintCloudSHY", (0.0, 0.0, 0.0, 0.0), "RGB"),
        ("SHZ", "VoxGlintCloudSHZ", (0.0, 0.0, 0.0, 0.0), "RGB"),
        ("SHStrength", "VoxGlintCloudSHStrength", 0.0, ""),
        ("SHCeiling", "VoxGlintCloudSHCeiling", 0.7, ""),
        ("Moon", "VoxGlintCloudMoon", (0.0, 0.0, 1.0, 0.0), "RGBA"),
        ("StrikeHigh", "VoxGlintCloudLightningHigh", (0.0, 0.0, 0.0, 0.0), "RGBA"),
        ("StrikeLow", "VoxGlintCloudLightningLow", (0.0, 0.0, 0.0, 0.0), "RGB"),
    )
    for i, (pin, name, default, channel) in enumerate(material_inputs):
        terms[pin] = (parameter(material, name, default, 1200, 1180 + 120 * i), channel)
    return terms


def configure_volume_optics(material):
    advanced = [node for node in graph_nodes(material)
                if isinstance(node, unreal.MaterialExpressionVolumetricAdvancedMaterialOutput)]
    if len(advanced) != 1:
        raise RuntimeError(f"Expected one volumetric advanced output in {material.get_path_name()}")
    # Trace bounced ground light through the native density to reveal the cloud base.
    advanced[0].set_editor_property("ground_contribution", True)
    terms = volume_inputs(material)
    extinction = custom(material, CLOUD_EXTINCTION, EXTINCTION_CODE, 1650, 730,
                        {key: terms[key] for key in ("Density", "Fade", "TraceKm")})
    emission = custom(material, CLOUD_EMISSION, EMISSION_CODE, 1650, 1050, terms)
    output(extinction, EXTINCTION)
    output(emission, EMISSIVE)


def check_volume(material):
    for prop, expected in ((EMISSIVE, CLOUD_EMISSION), (EXTINCTION, CLOUD_EXTINCTION)):
        node, _ = property_source(material, prop)
        if not isinstance(node, unreal.MaterialExpressionCustom) or str(node.get_editor_property("description")) != expected:
            raise RuntimeError(f"{material.get_path_name()} is missing the VoxGlint {prop} expression")


def cloud_layer_function(function):
    nodes = LIB.get_material_function_expressions(function)
    inputs = [node for node in nodes if isinstance(node, unreal.MaterialExpressionFunctionInput)]
    outputs = {str(node.get_editor_property("output_name")): node for node in nodes
               if isinstance(node, unreal.MaterialExpressionFunctionOutput)}
    pins = {
        "Altidue 0-1": "",
        "Coverage Multiplier": "Coverage",
        "Independent Coverage": "Independent",
        "Extinction Scale": "Extinction",
        "Formation Offset": "FormationOffset",
        "Mip Offset": "MipOffset",
        "Painted Coverage": "Painted",
        "Formation Texture Scale": "FormationScale",
    }
    if len(inputs) != 1 or str(inputs[0].get_editor_property("input_name")) != "Normalized Altitude" or outputs.keys() != pins.keys():
        raise RuntimeError(f"Unexpected Fab layer map signature in {function.get_path_name()}")
    height = unreal.CustomInput()
    height.set_editor_property("input_name", "Height")
    extra_outputs = []
    for name in filter(None, pins.values()):
        item = unreal.CustomOutput()
        item.set_editor_properties({"output_name": name, "output_type": unreal.CustomMaterialOutputType.CMOT_FLOAT1})
        extra_outputs.append(item)
    profile = LIB.create_material_expression_in_function(function, unreal.MaterialExpressionCustom, 0, 0)
    profile.set_editor_properties({
        "description": LAYER_PROFILE_DESCRIPTION,
        "output_type": unreal.CustomMaterialOutputType.CMOT_FLOAT1,
        "inputs": [height],
        "additional_outputs": extra_outputs,
        "code": LAYER_PROFILE_CODE,
    })
    connect((inputs[0], ""), profile, "Height")
    for name, pin in pins.items():
        connect((profile, pin), outputs[name], "")
    for node in nodes:
        if node not in inputs and node not in outputs.values():
            LIB.delete_material_expression_in_function(function, node)


def graph_nodes(graph):
    if isinstance(graph, unreal.MaterialFunction):
        return LIB.get_material_function_expressions(graph)
    return LIB.get_material_expressions(graph)


def graph_inputs(graph, node):
    sources = (LIB.get_inputs_for_material_function_expression(graph, node) if isinstance(graph, unreal.MaterialFunction)
               else LIB.get_inputs_for_material_expression(graph, node))
    return {str(name): (source, LIB.get_input_node_output_name_for_material_expression(node, source))
            for name, source in zip(LIB.get_material_expression_input_names(node), sources) if source is not None}


def replace_function_calls(graph, original, source, replacement):
    nodes = {node.get_name(): node for node in graph_nodes(graph)}
    calls = [node for node in graph_nodes(original) if isinstance(node, unreal.MaterialExpressionMaterialFunctionCall)
             and node.get_editor_property("material_function") == source]
    if not calls:
        raise RuntimeError(f"{original.get_path_name()} has no calls to {source.get_path_name()}")
    changed = False
    for vendor_call in calls:
        node = nodes.get(vendor_call.get_name())
        if not isinstance(node, unreal.MaterialExpressionMaterialFunctionCall):
            raise RuntimeError(f"{graph.get_path_name()} is missing the call {vendor_call.get_name()}")
        if node.get_editor_property("material_function") != replacement:
            node.set_editor_property("material_function", replacement)
            changed = True
        # Reconnect the copied call explicitly. Material-function retargeting can leave valid
        # input names with no links when an editor-only graph is modified by a commandlet.
        current = graph_inputs(graph, node)
        for name, (vendor_node, output_pin) in graph_inputs(original, vendor_call).items():
            expression = nodes.get(vendor_node.get_name())
            if expression is None:
                raise RuntimeError(f"{graph.get_path_name()} is missing {vendor_node.get_name()}")
            if current.get(name) != (expression, output_pin):
                connect((expression, output_pin), node, name)
                changed = True
    return changed


def install_two_layer_functions(assets, vendor_profile, vendor_density):
    # Fab normally draws its layer map from its Blueprint. Supply the missing
    # map while keeping the rest of the native conservative density graph intact.
    profile = derive(assets, vendor_profile, "MF_VoxGlintUdsCloudLayerMap", unreal.MaterialFunction)
    cloud_layer_function(profile)
    LIB.update_material_function(profile)
    save(assets, profile)
    density = derive(assets, vendor_density, "MF_VoxGlintUdsCloudDensity", unreal.MaterialFunction)
    replace_function_calls(density, vendor_density, vendor_profile, profile)
    if len(graph_nodes(density)) != len(graph_nodes(vendor_density)):
        raise RuntimeError("Derived conservative density graph has unexpected expressions")
    LIB.update_material_function(density)
    save(assets, density)
    return density, profile


def check_vendor_extinction(material, vendor, extinction):
    def calls(graph):
        return {node.get_name() for node in graph_nodes(graph)
                if isinstance(node, unreal.MaterialExpressionMaterialFunctionCall)
                and node.get_editor_property("material_function") == extinction}

    expected = calls(vendor)
    if not expected or calls(material) != expected:
        raise RuntimeError(f"{material.get_path_name()} must use the native Fab extinction function")
    unreal.log(f"VOXGLINT_FAB_NATIVE_EXTINCTION {material.get_name()} {extinction.get_path_name()}")


def fog_alpha(material):
    blend, _ = property_source(material, EMISSIVE)
    if not isinstance(blend, unreal.MaterialExpressionLinearInterpolate):
        raise RuntimeError(f"Unexpected Fab cloud fog blend in {material.get_path_name()}")
    names = LIB.get_material_expression_input_names(blend)
    inputs = LIB.get_inputs_for_material_expression(material, blend)
    alpha = next((node for name, node in zip(names, inputs) if name == "Alpha"), None)
    if alpha is None:
        raise RuntimeError(f"Fab cloud fog has no density input in {material.get_path_name()}")
    return blend, alpha


def add_fog_weight(material):
    blend, alpha = fog_alpha(material)
    alpha_pin = LIB.get_input_node_output_name_for_material_expression(blend, alpha)
    fade = parameter(material, FOG_WEIGHT, 0.0, 600, 610)
    multiply = LIB.create_material_expression(material, unreal.MaterialExpressionMultiply, 870, 610)
    connect((alpha, alpha_pin), multiply, "A")
    connect((fade, ""), multiply, "B")
    connect((multiply, ""), blend, "Alpha")


def check_fog(material):
    _, alpha = fog_alpha(material)
    has_weight = any(isinstance(node, unreal.MaterialExpressionScalarParameter) and
                     str(node.get_editor_property("parameter_name")) == FOG_WEIGHT
                     for node in LIB.get_inputs_for_material_expression(material, alpha))
    if not has_weight:
        raise RuntimeError(f"{material.get_path_name()} is missing the VoxGlint cloud fog blend weight")


def instance(assets, source, parent, name, two_layers):
    material = derive(assets, source, name, unreal.MaterialInstanceConstant)
    LIB.set_material_instance_parent(material, parent)
    switches = {"TwoLayers": two_layers, "Apply Drawn Target": False}
    for switch, value in switches.items():
        LIB.set_material_instance_static_switch_parameter_value(material, switch, value,
                                                                update_material_instance=False)
    LIB.update_material_instance(material)
    for switch, value in switches.items():
        if LIB.get_material_instance_static_switch_parameter_value(material, switch) != value:
            raise RuntimeError(f"Unexpected {switch} setting in {material.get_path_name()}")
    save(assets, material)
    return material


def install():
    assets = unreal.get_editor_subsystem(unreal.EditorAssetSubsystem)
    cloud_source = get_asset(assets, f"{VENDOR}/Volumetric_Clouds", unreal.Material)
    fog_source = get_asset(assets, f"{VENDOR}/Cloud_Fog_PostProcess", unreal.Material)
    single_source = get_asset(assets, f"{INSTANCES}/Volumetric_Clouds_default", unreal.MaterialInstanceConstant)
    double_source = get_asset(assets, f"{INSTANCES}/Volumetric_Clouds_2L", unreal.MaterialInstanceConstant)
    fog_instance = get_asset(assets, f"{INSTANCES}/Cloud_Fog_PostProcess_2L", unreal.MaterialInstanceConstant)
    functions = f"{VENDOR}/Material_Functions"
    get_asset(assets, f"{functions}/UDS_VolumetricClouds_MPC", unreal.MaterialParameterCollection)
    vendor_profile = get_asset(assets, f"{functions}/VolumetricCloudLayerMapSample", unreal.MaterialFunction)
    vendor_density = get_asset(assets, f"{functions}/Volumetric_Clouds_Conservative_Density", unreal.MaterialFunction)
    vendor_extinction = get_asset(assets, f"{functions}/Volumetric_Clouds_Extinction", unreal.MaterialFunction)

    rebuild_cloud_packages(assets)
    density, profile = install_two_layer_functions(assets, vendor_profile, vendor_density)
    cloud = derive(assets, cloud_source, "M_VoxGlintUdsClouds", unreal.Material)
    configure_volume_optics(cloud)
    replace_function_calls(cloud, cloud_source, vendor_density, density)
    check_volume(cloud)
    check_vendor_extinction(cloud, cloud_source, vendor_extinction)
    LIB.recompile_material(cloud)
    save(assets, cloud)
    single = instance(assets, single_source, cloud, "MI_VoxGlintUdsClouds", False)
    double = instance(assets, double_source, single, "MI_VoxGlintUdsClouds_2L", True)

    fog = derive(assets, fog_source, "M_VoxGlintUdsCloudFog", unreal.Material)
    add_fog_weight(fog)
    replace_function_calls(fog, fog_source, vendor_density, density)
    check_fog(fog)
    check_vendor_extinction(fog, fog_source, vendor_extinction)
    LIB.recompile_material(fog)
    save(assets, fog)
    fog_single = instance(assets, fog_instance, fog, "MI_VoxGlintUdsCloudFog", False)
    fog_double = instance(assets, fog_instance, fog, "MI_VoxGlintUdsCloudFog_2L", True)
    if not unreal.VoxGlintFabWeatherAssets.build_cloud_light_rays():
        raise RuntimeError("Could not assemble the Fab Niagara cloud light rays for this engine version")
    rays = get_asset(assets, f"{OUTPUT}/NS_VoxGlintUdsCloudLightRays", unreal.NiagaraSystem)
    result = [asset.get_path_name() for asset in
              (profile, density, cloud, single, double, fog, fog_single, fog_double, rays)]
    unreal.log(f"VOXGLINT_FAB_CLOUDS_READY variants={len(result)}")
    return result


if __name__ == "__main__":
    install()
