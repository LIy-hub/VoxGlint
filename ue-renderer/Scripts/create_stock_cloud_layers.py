"""Stack the built-in Epic cloud preset at three altitudes in one volume material."""
from pathlib import Path

import unreal

from create_terrain_materials import assets, custom_inputs, library, link, tools


ENGINE = "/Engine/EngineSky/VolumetricClouds/m_SimpleVolumetricCloud"
MASTER = "/Game/Bridge/M_EpicCloudLayers"
INSTANCE = "/Game/Bridge/MI_EpicCloudLayers"
STOCK_MASTER = "/Game/Bridge/M_McStockCloudVolume"
STOCK_INSTANCE = "/Game/Bridge/MI_McStockCloudVolume"
VOLUME_CLOUD_INCLUDE = "/MinecraftUEViewer/Private/McVolumeCloud.ush"
CUMULUS_SHADER = Path(__file__).resolve().parents[1] / "Shaders" / "Private" / "McCloudStudy.ush"

# The preset receives its own 0..1 height in each band. The other channels identify
# the band, scale its optical density and leave clear air between neighbouring bands.
BANDS = """
float index = H < 0.418 ? 0.0 : (H < 0.710 ? 1.0 : 2.0);
float bottom = index < 0.5 ? 0.0 : (index < 1.5 ? 0.435 : 0.75);
float depth = index < 0.5 ? 0.40 : (index < 1.5 ? 0.24 : 0.235);
float local = (H - bottom) / depth;
float weight = index < 0.5 ? smoothstep(0.0, 0.08, max(Coverage, Rain))
             : (index < 1.5 ? (Tier >= 1.0 ? Middle * 0.48 : 0.0)
                             : (Tier >= 2.0 ? Upper * 0.14 : 0.0));
float edge = smoothstep(0.0, 0.05, local) * (1.0 - smoothstep(0.92, 1.0, local));
return float4(saturate(local), index, weight * edge, (weight > 0.0 && edge > 0.0) ? 1.0 : 0.0);
"""

COORDINATES = """
float2 xy = Position.xy * 0.00001;
float2 drift = Clock * Wind.xy;
if (Band.y > 0.5 && Band.y < 1.5)
{
    xy = float2(0.8 * xy.x - 0.6 * xy.y, 0.6 * xy.x + 0.8 * xy.y) * 1.35
       + MiddlePlacement.xy + drift * float2(0.46, -0.24);
}
else if (Band.y >= 1.5)
{
    xy = float2(0.60 * xy.x + 0.80 * xy.y, -0.80 * xy.x + 0.60 * xy.y)
       * float2(0.65, 1.75) + UpperPlacement.xy + drift * float2(-0.32, 0.76);
}
// Give the stock noise the same vertical coordinates as its single-layer reference.
return float3(xy * 100000.0, Position.z + (Band.x * 4.4 - H * 6.4) * 100000.0);
"""


def preset_copy(source, target):
    if assets.does_asset_exist(target):
        return assets.load_asset(target)
    folder, name = target.rsplit("/", 1)
    return tools.duplicate_asset(name, folder, unreal.load_asset(source))


def cloud_input(material, expression, pin):
    pins = library.get_material_expression_input_names(expression)
    inputs = library.get_inputs_for_material_expression(material, expression)
    for name, node in zip(pins, inputs):
        if str(name) == pin and node:
            return node, library.get_input_node_output_name_for_material_expression(expression, node)
    return None


def bind_storm_animation_clock(material):
    nodes = library.get_material_expressions(material)
    # The other stock Time node only feeds a disconnected layout branch.
    storm_time = next((node for node in nodes if isinstance(node, unreal.MaterialExpressionTime)
                       and node.get_name() == "MaterialExpressionTime_2"), None)
    if storm_time is None:
        raise RuntimeError(f"Missing stock storm Time expression in {material.get_name()}")
    consumers = [(node, str(pin)) for node in nodes for pin, source in zip(
        library.get_material_expression_input_names(node), library.get_inputs_for_material_expression(material, node))
        if source == storm_time]
    if not consumers:
        return False

    clock = next((node for node in nodes if isinstance(node, unreal.MaterialExpressionScalarParameter)
                  and str(node.get_editor_property("parameter_name")) == "EnvClock"), None)
    if clock is None:
        clock = library.create_material_expression(material, unreal.MaterialExpressionScalarParameter, -1350, -2048)
        clock.set_editor_property("parameter_name", "EnvClock")

    replacement = clock
    if storm_time.get_editor_property("override_period"):
        period = storm_time.get_editor_property("period")
        replacement = library.create_material_expression(material, unreal.MaterialExpressionCustom, -1090, -2048)
        replacement.set_editor_properties({
            "description": "Bridge storm animation clock",
            "inputs": custom_inputs("Clock"),
            "output_type": unreal.CustomMaterialOutputType.CMOT_FLOAT1,
            "code": f"return fmod(Clock, float({period:.9g}));" if period else "return 0.0;",
        })
        link(clock, replacement, "Clock")
    for node, pin in consumers:
        link(replacement, node, "" if pin == "None" else pin)
    return True


def save_storm_animation_clock(material):
    if bind_storm_animation_clock(material):
        library.recompile_material(material)
        if not assets.save_loaded_asset(material, False):
            raise RuntimeError(f"Could not save the storm animation clock in {material.get_name()}")


def update_storm_animation_clock_masters():
    for path in (MASTER, STOCK_MASTER):
        material = assets.load_asset(path)
        if material is None:
            raise RuntimeError(f"Missing cloud material {path}")
        save_storm_animation_clock(material)


def build_epic_erosion_lod(material, nodes, tagged, expression):
    texture = next(n for n in nodes if isinstance(n, unreal.MaterialExpressionTextureObjectParameter)
                   and str(n.get_editor_property("parameter_name")) == "Noise_Texture3D")
    bias = next(n for n in nodes if isinstance(n, unreal.MaterialExpressionVectorParameter)
                and str(n.get_editor_property("parameter_name")) == "Noise_Bias")
    channel_outputs = {"RGB": "return", "R": "SampleR", "G": "SampleG", "B": "SampleB"}
    extra_outputs = []
    for name in ("SampleR", "SampleG", "SampleB"):
        output = unreal.CustomOutput()
        output.set_editor_properties(dict(output_name=name, output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT1))
        extra_outputs.append(output)

    for bias_pin, neutral in (("Noise2", "Bias.xxx"), ("Noise3", "float3(0.5, 0.5, Bias)")):
        title = f"Distance-filtered Epic {bias_pin}"
        old_sample = None
        if title in tagged:
            uvw = cloud_input(material, tagged[title], "UVW")
        else:
            # Find the authored high-frequency branches by the named bias pins. Noise1 stays on the stock path.
            for node in nodes:
                if not isinstance(node, unreal.MaterialExpressionSubtract):
                    continue
                source = cloud_input(material, node, "B")
                if source and isinstance(source[0], unreal.MaterialExpressionReroute):
                    if cloud_input(material, source[0], "None") == (bias, bias_pin):
                        old_sample, _ = cloud_input(material, node, "A")
                        break
            if not isinstance(old_sample, unreal.MaterialExpressionTextureSample):
                raise RuntimeError(f"Could not find Epic volume sample for {bias_pin}")
            uvw = cloud_input(material, old_sample, "UVs")
        if not uvw:
            raise RuntimeError(f"Could not find Epic volume coordinates for {bias_pin}")
        filtered = expression(title, f"""
float3 sampleValue = McCloudErosionSample(Noise, NoiseSampler, UVW, {neutral}, McCloudViewDistanceKm(Parameters));
SampleR = sampleValue.r;
SampleG = sampleValue.g;
SampleB = sampleValue.b;
return sampleValue;
""", 3, -660, 540 if bias_pin == "Noise2" else 780, UVW=uvw, Bias=(bias, bias_pin), Noise=texture)
        filtered.set_editor_properties(dict(include_file_paths=[VOLUME_CLOUD_INCLUDE], additional_outputs=extra_outputs))
        if old_sample:
            for dst in nodes:
                pins = library.get_material_expression_input_names(dst)
                inputs = library.get_inputs_for_material_expression(material, dst)
                for pin, src in zip(pins, inputs):
                    if src == old_sample:
                        channel = library.get_input_node_output_name_for_material_expression(dst, src)
                        link(filtered, dst, str(pin), channel_outputs[str(channel)])


def build_stock_cloud_volume():
    master = preset_copy(ENGINE, STOCK_MASTER)
    instance = preset_copy(ENGINE + "_Inst", STOCK_INSTANCE)
    if not master or not instance:
        raise RuntimeError("Could not duplicate the Epic single-layer fallback cloud")
    save_storm_animation_clock(master)
    if instance.get_editor_property("parent") != master:
        library.set_material_instance_parent(instance, master)
        library.update_material_instance(instance)
    if not assets.save_loaded_asset(instance, False):
        raise RuntimeError("Could not save the Epic single-layer fallback instance")


def build_cloud():
    unreal.AssetRegistryHelpers.get_asset_registry().scan_paths_synchronous(["/Engine/EngineSky/VolumetricClouds", "/Game/Bridge"])
    master = preset_copy(ENGINE, MASTER)
    if not master:
        raise RuntimeError(f"Could not duplicate Epic cloud material {ENGINE}")
    original = list(library.get_material_expressions(master))
    tagged = {str(n.get_editor_property("description")): n for n in original
              if isinstance(n, unreal.MaterialExpressionCustom)}
    editing = "Epic cloud altitude bands" in tagged

    def scalar(name, value, y):
        n = library.create_material_expression(master, unreal.MaterialExpressionScalarParameter, -3700, y)
        n.set_editor_property("parameter_name", name)
        n.set_editor_property("default_value", value)
        return n

    def vector(name, value, y):
        n = library.create_material_expression(master, unreal.MaterialExpressionVectorParameter, -3700, y)
        n.set_editor_property("parameter_name", name)
        n.set_editor_property("default_value", unreal.LinearColor(*value))
        return n

    def expression(title, code, channels, x, y, **inputs):
        n = tagged.get(title) or library.create_material_expression(master, unreal.MaterialExpressionCustom, x, y)
        n.set_editor_property("description", title)
        n.set_editor_property("inputs", custom_inputs(*inputs))
        n.set_editor_property("output_type", getattr(unreal.CustomMaterialOutputType, f"CMOT_FLOAT{channels}"))
        n.set_editor_property("code", code)
        for pin, src in inputs.items():
            node, output = src if isinstance(src, tuple) else (src, "")
            link(node, n, pin, output)
        return n

    if editing:
        for title, code in [("Epic cloud altitude bands", BANDS), ("Epic layer sample position", COORDINATES)]:
            tagged[title].set_editor_property("code", code)
    else:
        # Record the stock connections before inserting the coordinate adapters.
        height_edges, position_edges, coverage_edges = [], [], []
        for dst in original:
            pins = library.get_material_expression_input_names(dst)
            for pin, src in zip(pins, library.get_inputs_for_material_expression(master, dst)):
                if not src:
                    continue
                if isinstance(src, unreal.MaterialExpressionCloudSampleAttribute):
                    output = library.get_input_node_output_name_for_material_expression(dst, src)
                    if output == "NormAltitudeInLayer":
                        height_edges.append((src, dst, str(pin)))
                elif isinstance(src, unreal.MaterialExpressionWorldPosition) and isinstance(dst, unreal.MaterialExpressionDivide):
                    position_edges.append((src, dst, str(pin)))
                elif isinstance(src, unreal.MaterialExpressionScalarParameter) and str(src.get_editor_property("parameter_name")) == "Cloud_GlobalCoverage":
                    coverage_edges.append((src, dst, str(pin)))
        if not height_edges or len(position_edges) != 1 or not coverage_edges:
            raise RuntimeError("Epic cloud graph has changed. Check its sample position, height and coverage inputs.")
        h = (height_edges[0][0], "NormAltitudeInLayer")
        coverage = scalar("CloudCoverage", 0.5, 150)
        rain = scalar("CloudWeather", 0.0, 320)
        band = expression("Epic cloud altitude bands", BANDS, 4, -3300, 100, H=h, Coverage=coverage, Rain=rain,
                          Tier=scalar("CloudQualityTier", 3.0, 480), Middle=scalar("MidCloudAmount", 1.0, 650),
                          Upper=scalar("CirrusAmount", 1.0, 820))
        height = expression("Epic layer local height", "return Band.x;", 1, -3000, -80, Band=band)
        coords = expression("Epic layer sample position", COORDINATES, 3, -3000, 120,
                            Position=(position_edges[0][0], "XYZ"), Band=band, H=h,
                            Clock=scalar("EnvClock", 0.0, 990), Wind=vector("WindVector", (.022,.009,0,0), 1150),
                            MiddlePlacement=vector("MiddlePlacementKm", (17,32,0,0), 1310),
                            UpperPlacement=vector("UpperPlacementKm", (-36,21,0,0), 1470))
        local_coverage = expression("Epic layer coverage",
                                    "return Base + (Band.y < 0.5 ? (Coverage - 0.5) * 0.70 : 0.0) + Rain * 0.36;",
                                    1, -3000, 350, Base=coverage_edges[0][0], Band=band, Coverage=coverage, Rain=rain)
        for _,dst,pin in height_edges:
            link(height, dst, pin)
        for _,dst,pin in position_edges:
            link(coords, dst, pin)
        for _,dst,pin in coverage_edges:
            link(local_coverage, dst, pin)

        prop = unreal.MaterialProperty.MP_SUBSURFACE_COLOR
        ext = library.get_material_property_input_node(master, prop)
        ext_pin = library.get_material_property_input_node_output_name(master, prop)
        density = expression("Epic layer optical density", "return Stock * Band.z;", 3, 1000, 100,
                             Stock=(ext, ext_pin), Band=band)
        if not library.connect_material_property(density, "", prop):
            raise RuntimeError("Could not connect the stock cloud extinction")
        out = next(n for n in original if isinstance(n, unreal.MaterialExpressionVolumetricAdvancedMaterialOutput))
        pins = library.get_material_expression_input_names(out)
        ins = library.get_inputs_for_material_expression(master, out)
        stock = next(n for pin,n in zip(pins,ins) if str(pin) == "ConservativeDensity")
        output = library.get_input_node_output_name_for_material_expression(out, stock)
        occupancy = expression("Epic layer empty space", "return float4(Stock.x * Band.w, Stock.yzw);",
                               4, 1000, 360, Stock=(stock,output), Band=band)
        link(occupancy, out, "ConservativeDensity")
    # The native component changes its height only inside the weather transition. Convert
    # that normalized height to each cloud domain before interpolating optical coefficients.
    current = list(library.get_material_expressions(master))
    tagged.update({str(n.get_editor_property("description")): n for n in current
                   if isinstance(n, unreal.MaterialExpressionCustom)})
    build_epic_erosion_lod(master, current, tagged, expression)

    def parameter(name, value, y):
        return next((n for n in current if isinstance(n, unreal.MaterialExpressionScalarParameter)
                     and str(n.get_editor_property("parameter_name")) == name), None) or scalar(name, value, y)

    cloud_attr = next(n for n in current if isinstance(n, unreal.MaterialExpressionCloudSampleAttribute))
    world_attr = next(n for n in current if isinstance(n, unreal.MaterialExpressionWorldPosition))
    fraction = parameter("WeatherHeightFraction", 1.0, 1650)
    mix = parameter("WeatherVolumeMix", 1.0, 1810)
    absolute_height = expression("Weather height in reference shell", "return H * Fraction;",
                                 1, -3450, -180, H=(cloud_attr, "NormAltitudeInLayer"), Fraction=fraction)
    for title in ("Epic cloud altitude bands", "Epic layer sample position"):
        link(absolute_height, tagged[title], "H")

    path = "/Game/CloudStudy/T_CloudValueLattice"
    lattice_asset = assets.load_asset(path)
    if not lattice_asset:
        raise RuntimeError(f"Missing fair-weather transition lattice {path}")
    transition_lattice = next((n for n in current if isinstance(n, unreal.MaterialExpressionTextureObject)
                               and n.get_editor_property("texture") == lattice_asset), None)
    if transition_lattice is None:
        transition_lattice = library.create_material_expression(master, unreal.MaterialExpressionTextureObject, -3700, 1950)
        transition_lattice.set_editor_properties(dict(texture=lattice_asset,
            sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_GRAYSCALE))
    fair_sample = expression("Fair cumulus at weather transition", r"""
[branch] if (Mix >= 1.0 || ResolvedView.RealTimeReflectionCapture != 0.0 ||
             ResolvedView.RenderingReflectionCaptureMask != 0.0)
    return float2(0.0, 1.0);
float Height = PhysicalHeight * (6.4 / 1.5);
[branch] if (Height <= 0.0 || Height >= 1.0)
    return float2(0.0, 1.0);
const float3 ShapeOffset = float3(38.59, 18.91, 23.79);
const float3 WeatherOffset = float3(60.76, 9.54, 0.0);
""" + CUMULUS_SHADER.read_text(encoding="utf-8"), 2, -200, 800, Position=(world_attr, "XYZ"),
                             PhysicalHeight=absolute_height, Mix=mix, Lattice=transition_lattice)
    fair_sample.set_editor_property("include_file_paths", [VOLUME_CLOUD_INCLUDE])
    blend_extinction = expression("Blend fair and weather extinction", r"""
float weight = (ResolvedView.RealTimeReflectionCapture != 0.0 ||
                ResolvedView.RenderingReflectionCaptureMask != 0.0) ? 1.0 : Mix;
return lerp(Fair.x.xxx, Weather, weight);
""", 3, 1220, 160, Fair=fair_sample, Weather=tagged["Epic layer optical density"], Mix=mix)
    # On rebuild the lighting graph may already depend on the active extinction expression.
    if not library.connect_material_property(blend_extinction, "", unreal.MaterialProperty.MP_SUBSURFACE_COLOR):
        raise RuntimeError("Could not connect weather transition extinction")
    advanced = next(n for n in current if isinstance(n, unreal.MaterialExpressionVolumetricAdvancedMaterialOutput))
    occupancy = expression("Weather transition occupancy", r"""
float fair = Mix < 1.0 && PhysicalHeight > 0.0 && PhysicalHeight < (1.5 / 6.4) ? 1.0 : 0.0;
return float4(max(fair, Weather.x), Weather.yzw);
""", 4, 1200, 420, Weather=tagged["Epic layer empty space"], Mix=mix, PhysicalHeight=absolute_height)
    link(occupancy, advanced, "ConservativeDensity")

    bind_storm_animation_clock(master)
    library.recompile_material(master)
    if not assets.save_loaded_asset(master, False):
        raise RuntimeError("Could not save the stacked Epic cloud material")

    # The stock instance supplies the weather layout, height-profile atlas, Perlin–Worley
    # volume, lighting and authored parameter overrides. Keep those overrides intact.
    instance = preset_copy(ENGINE + "_Inst", INSTANCE)
    if not instance:
        raise RuntimeError("Could not duplicate the Epic cloud preset")
    if instance.get_editor_property("parent") != master:
        library.set_material_instance_parent(instance, master)
        library.update_material_instance(instance)
        if not assets.save_loaded_asset(instance, False):
            raise RuntimeError("Could not save the stacked Epic cloud preset")
    unreal.log("MCUE_EPIC_CLOUD_LAYERS_SAVED")
