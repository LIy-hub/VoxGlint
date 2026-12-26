"""Create the Windows renderer ZIP consumed by the Fabric offline installer."""

import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import stat
import zipfile


PREFIX = "minecraftue-renderer/"
MANIFEST = "voxglint-renderer-manifest.properties"
SHIPPING_EXE = "MinecraftUEViewer/Binaries/Win64/MinecraftUEViewer-Win64-Shipping.exe"
PAKS = "MinecraftUEViewer/Content/Paks/"
REQUIRED = {
    SHIPPING_EXE, "MinecraftUEViewer.exe",
    PAKS + "global.utoc", PAKS + "global.ucas", PAKS + "MinecraftUEViewer-Windows.pak",
    PAKS + "MinecraftUEViewer-Windows.utoc", PAKS + "MinecraftUEViewer-Windows.ucas",
    "LICENSE", "NOTICE", "THIRD_PARTY_NOTICES.md", "WINDOWS-RUNTIME-TERMS.md",
}
PRIVATE_SUFFIXES = {".pdb", ".ilk", ".obj", ".lib", ".exp", ".log", ".dmp", ".ddc", ".uasset", ".umap"}
PRIVATE_DIRECTORIES = {"intermediate", "deriveddatacache", "saved", "screenshots", "profiling", "ultradynamicsky"}
VENDOR_PREFIX = "MinecraftUEViewer/Plugins/Upscalers/"
VENDOR_DLL_PREFIXES = ("nvngx_", "sl.", "amd_fidelityfx_", "libxess", "libxell")
VENDOR_CATALOG = Path(__file__).with_name("upscaler_runtime.json")


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def properties_key(name):
    def escape(character):
        if character in " \\=:# !":
            return "\\" + character
        if ord(character) >= 128:
            encoded = character.encode("utf-16-be")
            return "".join("\\u" + encoded[index:index + 2].hex() for index in range(0, len(encoded), 2))
        return character

    return "".join(escape(character) for character in name)


def files_to_package(renderer):
    names = set()
    files = []
    for path in sorted(renderer.rglob("*")):
        attributes = getattr(path.lstat(), "st_file_attributes", 0)
        if path.is_symlink() or attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise ValueError(f"Link in the staged renderer tree: {path}")
        if not path.is_file():
            continue
        name = path.relative_to(renderer).as_posix()
        lower = name.casefold()
        if lower in names:
            raise ValueError(f"Case-conflicting ZIP path: {name}")
        names.add(lower)
        components = set(PurePosixPath(lower).parts)
        if lower == MANIFEST or components & PRIVATE_DIRECTORIES or path.suffix.lower() in PRIVATE_SUFFIXES:
            raise ValueError(f"Unexpected staged file: {name}")
        if any(ord(character) < 32 for character in name) or "\\" in name:
            raise ValueError(f"Unsafe ZIP path: {name}")
        files.append((name, path))
    missing = REQUIRED - {name for name, _ in files}
    if missing:
        raise ValueError(f"Missing Shipping layout: {', '.join(sorted(missing))}")
    return files


def validate_vendor_payload(renderer, inventory, catalog, selected):
    plugins = [plugin for group in catalog.values() for plugin in group["plugins"]]
    plugin_names = {plugin["name"].casefold() for plugin in plugins}
    notice_dirs = {
        PurePosixPath(name.casefold()).parent.as_posix() for group in catalog.values() for name in group["notices"]
    }
    runtime_digests = {}
    descriptor_versions = {}
    notices = set()
    for name in selected:
        group = catalog[name]
        notices.update(path.casefold() for path in group["notices"])
        for plugin in group["plugins"]:
            root = f'{VENDOR_PREFIX}{plugin["name"]}/'.casefold()
            descriptor_versions[root + plugin["name"].casefold() + ".uplugin"] = plugin["version"]
            runtime_digests.update({
                root + binary["path"].casefold(): binary["sha256"] for binary in plugin["binaries"]
            })

    entries = {entry["path"].casefold(): entry for entry in inventory}
    missing = (runtime_digests.keys() | notices) - entries.keys()
    if missing:
        raise ValueError(f"Missing selected vendor runtime files or notices: {', '.join(sorted(missing))}")

    for name, entry in entries.items():
        path = PurePosixPath(name)
        if name in runtime_digests:
            if entry["sha256"] != runtime_digests[name]:
                raise ValueError(f'Unexpected vendor runtime checksum: {entry["path"]}')
        elif name in descriptor_versions:
            descriptor = json.loads((renderer / entry["path"]).read_text(encoding="utf-8-sig"))
            if descriptor.get("VersionName") != descriptor_versions[name]:
                raise ValueError(f'Unexpected vendor plugin version: {entry["path"]}')
        elif name in notices:
            if entry["bytes"] <= 0:
                raise ValueError(f'Empty vendor notice: {entry["path"]}')
        elif ("upscalers" in path.parts or plugin_names.intersection(path.parts[:-1])
              or (path.suffix == ".uplugin" and path.stem in plugin_names)
              or (path.suffix == ".dll" and path.name.startswith(VENDOR_DLL_PREFIXES))
              or notice_dirs.intersection(parent.as_posix() for parent in path.parents)):
            raise ValueError(f'Unexpected vendor file: {entry["path"]}')
    return sorted(entries[path]["path"] for path in runtime_digests)


def main():
    catalog = {group["name"]: group for group in json.loads(VENDOR_CATALOG.read_text(encoding="utf-8-sig"))}
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--renderer", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--protocol", required=True, type=int)
    parser.add_argument("--report", type=Path, required=True)
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--include-vendor-upscalers", action="store_true")
    selection.add_argument("--upscalers", nargs="+", choices=tuple(catalog))
    args = parser.parse_args()
    selected = list(catalog) if args.include_vendor_upscalers else list(dict.fromkeys(args.upscalers or ()))

    renderer = args.renderer.resolve(strict=True)
    archive = args.output.resolve()
    if archive.is_relative_to(renderer):
        raise ValueError("Keep the ZIP outside the staged renderer tree")
    if archive.exists() or args.report.exists():
        raise FileExistsError(f"Choose new output paths: {archive}, {args.report}")

    files = files_to_package(renderer)
    inventory = [{"path": name, "bytes": path.stat().st_size, "sha256": sha256(path)} for name, path in files]
    vendor_dlls = validate_vendor_payload(renderer, inventory, catalog, selected)
    properties = ["schema=1", f"version={args.version}", f"protocol={args.protocol}", "platform=windows-x64"]
    properties += [
        f"file.{properties_key(entry['path'])}={entry['bytes']}:{entry['sha256']}" for entry in inventory
    ]
    manifest = ("\n".join(properties) + "\n").encode("ascii")

    partial = archive.with_suffix(".zip.partial")
    try:
        with zipfile.ZipFile(partial, "x", compression=zipfile.ZIP_DEFLATED, compresslevel=5) as output:
            for name, path in files:
                output.write(path, PREFIX + name)
            output.writestr(PREFIX + MANIFEST, manifest)
        with zipfile.ZipFile(partial) as output:
            expected = {PREFIX + entry["path"]: entry["bytes"] for entry in inventory}
            expected[PREFIX + MANIFEST] = len(manifest)
            actual = {entry.filename: entry.file_size for entry in output.infolist()}
            if expected != actual or len(actual) != len(output.infolist()):
                raise ValueError("ZIP inventory differs from the staged renderer")
            bad_entry = output.testzip()
            if bad_entry:
                raise ValueError(f"ZIP CRC mismatch: {bad_entry}")
        partial.rename(archive)
    except BaseException:
        partial.unlink(missing_ok=True)
        raise

    metadata = {
        "file": archive.name, "version": args.version, "protocol": args.protocol,
        "archiveBytes": archive.stat().st_size, "sha256": sha256(archive),
        "manifestSha256": hashlib.sha256(manifest).hexdigest(),
        "installedBytes": sum(entry["bytes"] for entry in inventory) + len(manifest),
        "entries": len(inventory) + 1, "upscalers": selected, "vendorRuntimeDlls": vendor_dlls, "files": inventory,
    }
    args.report.write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({key: value for key, value in metadata.items() if key != "files"}, indent=2))


if __name__ == "__main__":
    main()
