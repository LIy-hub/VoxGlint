"""Generate local Unreal template assets and optionally repair project assets."""

import os
from pathlib import Path
import sys

import unreal

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True

from create_mc_materials import build_night_cloud_ambient, build_sky_materials, build_space_cloud_materials, build_water_textures
from create_stock_cloud_layers import INSTANCE, MASTER, STOCK_INSTANCE, STOCK_MASTER, build_cloud, build_stock_cloud_volume
from create_terrain_materials import assets


def main():
    lunar_input = os.environ.get("MCUE_LUNAR_INPUT")
    if lunar_input:
        from create_lunar_moon import SKY_DIR, import_texture

        compression = unreal.TextureCompressionSettings
        import_texture(SKY_DIR, "T_McMoonAlbedo_4K", compression.TC_BC7, srgb=True, resident=True)
        import_texture(SKY_DIR, "T_McMoonNormal_4K", compression.TC_NORMALMAP, resident=True)

    if not all(assets.does_asset_exist(f"/Game/Bridge/{name}") for name in ("T_WaterFoamLace", "T_WaterFoamMicro")):
        build_water_textures()

    updated_masters = set()
    for master, instance, build in ((MASTER, INSTANCE, build_cloud),
                                    (STOCK_MASTER, STOCK_INSTANCE, build_stock_cloud_volume)):
        if not all(assets.does_asset_exist(path) for path in (master, instance)):
            build()
            if not all(assets.does_asset_exist(path) for path in (master, instance)):
                raise RuntimeError(f"Cloud generation did not produce {master} and {instance}")
            updated_masters.add(master)
    if updated_masters:
        # Only edit locally generated masters. Leave the authored cloud study and
        # space material instances unchanged when preparing a public checkout.
        build_night_cloud_ambient(material_paths=updated_masters)
        build_space_cloud_materials(material_paths=updated_masters, update_instances=False)

    if not assets.does_asset_exist("/Game/Bridge/M_McSkyDome"):
        build_sky_materials()


if __name__ == "__main__":
    main()
