"""Create the synthetic adapter Blueprint in an isolated UE project."""

import unreal


ASSET_DIRECTORY = "/Game/VoxGlintTest/UDW"
PARENT_PATH = "/Script/MinecraftUEViewer.VoxGlintUdwAdapter"


def add_marker(graph, entry, marker):
    node = graph.add_call_function_node("/Script/Engine.KismetSystemLibrary.PrintString")
    if node is None or not (node.find_input_pin("InString").set_pin_value(marker)
                            and node.find_input_pin("bPrintToScreen").set_pin_value("false")
                            and entry.try_create_connection(node.find_execute_pin())):
        raise RuntimeError(f"Cannot add Blueprint marker {marker}")
    return node.find_then_pin()


def add_override(blueprint, name, accepted=True, marker=None):
    function = unreal.BlueprintEditorLibrary.add_function_override(blueprint, name)
    if function is None:
        raise RuntimeError(f"Cannot override {name}")
    graph = unreal.BlueprintGraphEditor.get_graph_editor(function)
    entry = graph.find_graph_entry_pin()
    (result,) = graph.list_nodes_of_class(unreal.K2Node_FunctionResult)
    returned = result.find_input_pin("ReturnValue")
    finish = result.find_execute_pin()
    entry.break_pin_links()
    returned.break_pin_links()
    finish.break_pin_links()
    if not returned.set_pin_value("true" if accepted else "false"):
        raise RuntimeError(f"{name} does not have a Boolean return pin")

    if marker:
        entry = add_marker(graph, entry, marker)
    if not entry.try_create_connection(finish):
        raise RuntimeError(f"Cannot connect the return node of {name}")


def create_fixture(asset_name, owns_effects):
    asset_path = f"{ASSET_DIRECTORY}/{asset_name}"
    class_path = f"{asset_path}.{asset_name}_C"
    assets = unreal.get_editor_subsystem(unreal.EditorAssetSubsystem)
    if not assets.does_asset_exist(asset_path):
        parent = unreal.load_class(None, PARENT_PATH)
        if parent is None:
            raise RuntimeError("Build MinecraftUEViewerEditor with the UDW adapter before creating the fixture")
        blueprint = unreal.BlueprintEditorLibrary.create_blueprint_asset_with_parent(asset_path, parent)
        if blueprint is None:
            raise RuntimeError(f"Cannot create {asset_path}")

        add_override(blueprint, "InitializeMinecraftWeather", marker="VOXGLINT_UDW_FIXTURE_INITIALIZED")
        add_override(blueprint, "ApplyMinecraftWeather", accepted=owns_effects)
        add_override(blueprint, "RenderMinecraftLightning", accepted=owns_effects,
                     marker="VOXGLINT_UDW_FIXTURE_LIGHTNING")
        end_play = unreal.BlueprintEditorLibrary.add_event_override(blueprint, "ReceiveEndPlay", unreal.IntPoint(0, 0))
        if end_play is None:
            raise RuntimeError(f"Cannot override End Play in {asset_path}")
        event_graph = unreal.BlueprintGraphEditor.get_graph_editor_by_name(blueprint, "EventGraph")
        add_marker(event_graph, end_play.find_then_pin(), "VOXGLINT_UDW_FIXTURE_STOPPED")

        if not unreal.BlueprintEditorLibrary.compile_blueprint(blueprint):
            raise RuntimeError(f"Cannot compile {asset_path}")
        if not assets.save_loaded_asset(blueprint):
            raise RuntimeError(f"Cannot save {asset_path}")

    actor_class = unreal.load_class(None, class_path)
    if actor_class is None:
        raise RuntimeError(f"Cannot load generated class {class_path}")
    default = unreal.get_default_object(actor_class)
    for name, args, expected in (
        ("InitializeMinecraftWeather", (None, None), True),
        ("ApplyMinecraftWeather", (unreal.VoxGlintUdwFrame(),), owns_effects),
        ("RenderMinecraftLightning", (unreal.MinecraftLightningEvent(),), owns_effects),
    ):
        if default.call_method(name, args=args) is not expected:
            raise RuntimeError(f"{asset_path} returned the wrong ownership for {name}")
    unreal.log(f"VOXGLINT_UDW_FIXTURE_READY {class_path}")


if __name__ == "__main__":
    create_fixture("BP_UdwFixture", owns_effects=True)
    create_fixture("BP_UdwDecliningFixture", owns_effects=False)
