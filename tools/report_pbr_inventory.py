"""Audit built-in PBR coverage against the actual vanilla blocks atlas.

Counts are texture entries, not blocks, and geometry references are static JSON
evidence rather than proof of what Minecraft or VoxGlint draws at runtime.
"""
import argparse
from collections import defaultdict
from functools import lru_cache
from io import BytesIO
import json
from pathlib import Path
import re
from zipfile import ZipFile

from PIL import Image


# Explicit exceptions: semantic translucency is not encoded solely by pixel alpha.
# Runtime/state-specific surfaces must not silently join the ordinary terrain batch.
TRANSLUCENT = re.compile(r'(^|_)(glass|honey_block|slime_block|water|lava|ice)(_|$)|^nether_portal$|^powder_snow$|^daylight_detector_')
EMISSIVE = re.compile(r'(^|_)(torch|lantern|froglight|shroomlight|glowstone|magma|beacon|jack_o_lantern|end_rod|crying_obsidian|emissive)(_|$)|(^|_)(lit|on)(_|$)|^(?:copper_bulb|(?:exposed|weathered|oxidized)_copper_bulb|redstone_lamp)(?:_|$)|^respawn_anchor_|^glow_lichen$|^sea_pickle$|^(?:soul_)?fire_[01]$')
DYNAMIC = re.compile(r'(^|_)(sign|hanging_sign|bed|shelf|shulker_box|item_frame|bell|conduit|chest|banner|piston|moving_piston|spawner|vault|trial_spawner|dried_ghast|creaking_heart|sculk_sensor|sculk_shrieker|sculk_catalyst|dragon_egg|suspicious_sand|suspicious_gravel)(_|$)|^enchanting_table_|^lectern_|^jukebox_|^chiseled_bookshelf_|^sniffer_egg_|^turtle_egg(?:_|$)|^tnt_|^potent_sulfur$|^end_portal_frame_|^(?:comparator|repeater)(?:_|$)|^observer_|^redstone_torch(?:_|$)|^crafter_.*(?:crafting|triggered)$')
# These are opaque cubic terrain families despite vegetation/ice names.
SOLID_TERRAIN = re.compile(r"^(?:packed_ice|blue_ice|(?:dead_)?(?:brain|bubble|fire|horn|tube)_coral_block|(?:pale_)?moss_block|grass_block_(?:top|side|snow)|(?:brown|red)_mushroom_block|mushroom_block_inside|mushroom_stem|nether_wart_block|warped_wart_block|dried_kelp_(?:top|bottom|side)|(?:stripped_)?(?:crimson|warped)_stem(?:_top)?)$")
OVERLAY = re.compile(r'^destroy_(?:oit_)?stage_|^debug\d*$|^test_|^structure_block|^jigsaw_')
PLANTS = re.compile(r'(^|_)(leaves|sapling|grass|fern|roots|vines|coral|coral_fan|moss|flower|petals|dripleaf|crop|bush|stem|sugar_cane|kelp|seagrass|mushroom|fungus|propagule|nether_wart|beetroots|carrots|potatoes|wheat|potted|tulip)(_|$)|^azalea_|^bamboo_(?:large|small|singleleaf|stage)|^cactus_|^chorus_|^cocoa_|^pitcher_|^lily_pad$|^bamboo_stalk$|^flowering_azalea_|^allium$|^azure_bluet$|^blue_orchid$|^cornflower$|^dandelion$|^golden_dandelion$|^oxeye_daisy$|^poppy$|^wither_rose$|^nether_sprouts$|^lilac_|^peony_|^sunflower_|^spore_blossom(?:_|$)|^wildflowers(?:_|$)|^leaf_litter$|^red_shrub$|^vine$|^(?:closed|open)_eyeblossom$|^torchflower$')


def local(value):
    if not isinstance(value, str):
        return None
    return value[10:] if value.startswith("minecraft:") else (None if ":" in value else value)


def all_models(node):
    if isinstance(node, dict):
        if isinstance(node.get("model"), str):
            yield node["model"]
        for k, v in node.items():
            if k != "model":
                yield from all_models(v)
    elif isinstance(node, list):
        for value in node:
            yield from all_models(value)


def atlas_members(jar, files):
    data = json.loads(jar.read("assets/minecraft/atlases/blocks.json"))
    members = {}
    for source in data["sources"]:
        kind = local(source.get("type"))
        if kind == "directory":
            folder = source["source"].rstrip("/") + "/"
            prefix = source["prefix"]
            trim = "assets/minecraft/textures/" + folder
            for path in files:
                if path.startswith(trim) and path.endswith(".png"):
                    members[prefix + path[len(trim):-4]] = path
        elif kind == "single":
            resource = local(source["resource"])
            sprite = local(source.get("sprite", source["resource"]))
            if resource is None or sprite is None:
                raise ValueError("Non-vanilla atlas single source")
            path = f"assets/minecraft/textures/{resource}.png"
            if path not in files:
                raise ValueError(f"Missing declared atlas resource: {path}")
            members[sprite] = path
        else:
            raise ValueError(f"Unsupported atlas source; update inventory parser: {kind}")
    return members, data["sources"]


def model_refs(jar, files):
    @lru_cache(None)
    def model(key):
        key = local(key)
        if not key:
            return {}, [], False
        path = f"assets/minecraft/models/{key}.json"
        if path not in files:
            return {}, [], False
        data = json.loads(jar.read(path))
        textures, faces, complete = model(data["parent"]) if data.get("parent") else ({}, [], True)
        if "elements" in data:
            faces = [face.get("texture") for element in data["elements"]
                     for face in element.get("faces", {}).values()]
        return textures | data.get("textures", {}), faces, complete

    def resolve(value, textures, local_alias=False):
        seen = set()
        translucent = False
        while True:
            if isinstance(value, dict):
                translucent |= value.get("force_translucent") is True
                value = value.get("sprite")
            if isinstance(value, str) and (value.startswith("#") or (local_alias and value in textures)):
                key = value[1:] if value.startswith("#") else value
                if key in seen:
                    return None, translucent
                seen.add(key)
                value = textures.get(key)
            else:
                return local(value), translucent

    face_refs, particle_refs, force_translucent = defaultdict(set), defaultdict(set), set()
    unresolved = []
    for path in sorted(files):
        if not path.startswith("assets/minecraft/blockstates/") or not path.endswith(".json"):
            continue
        block = path.rsplit("/", 1)[-1][:-5]
        for key in set(all_models(json.loads(jar.read(path)))):
            textures, faces, complete = model(key)
            particle, _ = resolve(textures.get("particle"), textures)
            if particle:
                particle_refs[particle].add(block)
            missing = 0
            for face in faces:
                sprite, translucent = resolve(face, textures, local_alias=True)
                if sprite:
                    face_refs[sprite].add(block)
                    if translucent:
                        force_translucent.add(sprite)
                else:
                    missing += 1
            if missing or not complete:
                unresolved.append({"block": block, "model": key, "unresolved_faces": missing,
                                   "missing_parent": not complete})
    return face_refs, particle_refs, force_translucent, unresolved


def classify(record):
    name = record["sprite"].removeprefix("block/")
    if record["in_pbr_manifest"]:
        return "covered", "Existing built-in map entry (fingerprint/runtime acceptance separate)."
    if not record["sprite"].startswith("block/"):
        return "dynamic_entity", "Explicit entity texture in the blocks atlas."
    if OVERLAY.search(name):
        return "overlay_debug", "Destruction overlay, debug or tool/structure visualization."
    if record["forced_translucent"] or (TRANSLUCENT.search(name) and not SOLID_TERRAIN.fullmatch(name)) or record["alpha"] == "partial":
        return "translucent", "Optical/volume semantics, forced translucency or intermediate PNG alpha; distinguish true render layer at runtime."
    if record["animated"]:
        return "animated", "Actual animation metadata; frame synchronization required."
    if EMISSIVE.search(name):
        return "emissive_state", "Potential self-emission or lit state; review live emission semantics."
    if DYNAMIC.search(name):
        return "dynamic_entity", "Runtime/stateful or block-entity-dependent family; require state-aware fixture."
    if not record["face_blocks"]:
        return "particle_only" if record["particle_blocks"] else "unreferenced_or_runtime", (
            "Particle slot only; no resolved terrain face." if record["particle_blocks"]
            else "No resolved static blockstate face; not necessarily unused at runtime.")
    if record["size"] != [16, 16]:
        return "unsupported_size", "Not static 16×16; requires separate map/UV qualification."
    if (PLANTS.search(name) and not SOLID_TERRAIN.fullmatch(name)) or record["alpha"] == "cutout":
        return ("foliage_plant" if PLANTS.search(name) else "cutout_structure",
                "Thin vegetation/tinted cutouts or binary alpha geometry; preserve alpha and mask.")
    if record["alpha"] == "opaque":
        return "ordinary_candidate", "Static opaque 16×16 texture referenced by a resolved model face."
    return "unsupported_alpha", "No visible pixels or unsupported alpha structure."


def report(client, pbr_names):
    with ZipFile(client) as jar:
        files = set(jar.namelist())
        members, sources = atlas_members(jar, files)
        faces, particles, translucent, unresolved = model_refs(jar, files)
        records = []
        for sprite, path in sorted(members.items()):
            metadata = json.loads(jar.read(path + ".mcmeta")) if path + ".mcmeta" in files else {}
            with Image.open(BytesIO(jar.read(path))) as src:
                image = src.convert("RGBA")
                histogram = image.getchannel("A").histogram()
                alpha = ("partial" if sum(histogram[1:255]) else "opaque" if not histogram[0]
                         else "cutout" if histogram[255] else "invisible")
                record = dict(sprite=sprite, source=path, size=list(image.size), alpha=alpha,
                              animated="animation" in metadata, metadata_keys=sorted(metadata),
                              forced_translucent=sprite in translucent,
                              face_blocks=sorted(faces[sprite]), particle_blocks=sorted(particles[sprite]),
                              in_pbr_manifest=sprite.startswith("block/") and sprite[6:] in pbr_names)
            # Keep independent factual dimensions, even when precedence chooses
            # a single primary work-stream category.
            name = sprite.removeprefix("block/")
            record["solid_terrain_name_exception"] = bool(SOLID_TERRAIN.fullmatch(name))
            record["semantic_flags"] = [label for label, regex in
                (("translucent_semantics", TRANSLUCENT), ("emissive_or_lit_state", EMISSIVE),
                 ("runtime_or_state_family", DYNAMIC), ("overlay_or_debug", OVERLAY),
                 ("vegetation_family", PLANTS)) if regex.search(name)]

            intrinsic_category, intrinsic_reason = classify(record | {"in_pbr_manifest": False})
            record["intrinsic_category"], record["intrinsic_reason"] = intrinsic_category, intrinsic_reason
            record["category"], record["reason"] = classify(record)
            records.append(record)
        groups = defaultdict(list)
        for record in records:
            groups[record["category"]].append(record["sprite"])
        ordinary_covered = sum(r["in_pbr_manifest"] and r["intrinsic_category"] == "ordinary_candidate" for r in records)
        ordinary_total = sum(r["intrinsic_category"] == "ordinary_candidate" for r in records)
        return dict(atlas_sources=sources, total_atlas_sprites=len(records),
                    pbr_manifest_entries=len(pbr_names),
                    pbr_names_absent_from_atlas=sorted(set(pbr_names)-{x[6:] for x in members if x.startswith("block/")}),
                    ordinary_denominator=ordinary_total, ordinary_covered=ordinary_covered,
                    ordinary_coverage=ordinary_covered/ordinary_total if ordinary_total else None,
                    counts={k: len(v) for k,v in sorted(groups.items())},
                    categories=dict(sorted(groups.items())), records=records,
                    unresolved_model_references=unresolved,
                    model_refs_not_in_atlas=sorted(set(faces)-set(members)),
                    limitations="Classification uses model geometry faces, PNG alpha, animation metadata and explicit semantic patterns; it is not runtime render-layer evidence, registry block count, or UE validation.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("client", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--names", type=Path, help="optional newline/whitespace list of explicit built-in texture names; default current bake_vanilla_pbr.NAMES")
    args = parser.parse_args()
    if args.names:
        names = args.names.read_text(encoding="utf-8").split()
    else:
        from bake_vanilla_pbr import NAMES
        names = NAMES
    audit = report(args.client, set(names))
    data = json.dumps(audit, ensure_ascii=False, indent=2)
    if args.output:
        args.output.write_text(data + "\n", encoding="utf-8")
        print(json.dumps({k: audit[k] for k in ("total_atlas_sprites","pbr_manifest_entries",
                     "ordinary_denominator","ordinary_covered","ordinary_coverage","counts")}, indent=2))
    else:
        print(data)


if __name__ == "__main__":
    main()
