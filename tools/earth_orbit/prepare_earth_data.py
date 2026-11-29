"""Bake two Unreal textures from registered, north-up global NASA Earth maps."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from io import BytesIO
from pathlib import Path
import time
from urllib.request import urlopen

import numpy as np
from PIL import Image, ImageChops


SOURCE_IMAGE_LIMIT = 240_000_000  # Blue Marble and GEBCO are 21600 x 10800.
WATER_TILES = (
    "https://gibs.earthdata.nasa.gov/wmts/epsg4326/best/"
    "MODIS_Terra_L3_Land_Water_Mask/default/2015-01-01/250m/4"
)
WATER_RGB = (168, 248, 255)  # NASA GIBS MODIS_Land_Water_Mask colormap.


def fetch_water(directory):
    """Decode the 20 x 10 EPSG:4326 tile mosaic at 10240 x 5120."""
    directory.mkdir(parents=True, exist_ok=True)
    coords = [(row, col) for row in range(10) for col in range(20)]
    mask = Image.new("L", (10240, 5120))

    def decode(data):
        with Image.open(BytesIO(data)) as tile:
            if tile.size != (512, 512):
                raise ValueError(f"Unexpected water tile size {tile.size}")
            rgba = np.asarray(tile.convert("RGBA"))
        water = np.all(rgba[..., :3] == WATER_RGB, axis=2)
        if np.any((rgba[..., 3] == 255) & ~water):
            raise ValueError("Water tile has an unexpected opaque classification")
        return Image.fromarray(water.astype(np.uint8) * 255)

    def load(coord):
        row, col = coord
        local = directory / f"{row}-{col}.png"
        if local.is_file():
            return coord, decode(local.read_bytes())
        url = f"{WATER_TILES}/{row}/{col}.png"
        for attempt in range(5):
            try:
                with urlopen(url, timeout=20) as response:
                    data = response.read()
                tile = decode(data)
                local.write_bytes(data)
                return coord, tile
            except OSError:
                if attempt == 4:
                    raise
                time.sleep(0.7 * (attempt + 1))

    with ThreadPoolExecutor(max_workers=14) as executor:
        for (row, col), tile in executor.map(load, coords):
            mask.paste(tile, (col * 512, row * 512))
    return mask


def read_map(path, size, mode, resample=Image.Resampling.LANCZOS):
    """Read a global equirectangular map with the antimeridian on the left edge."""
    with Image.open(path) as source:
        if source.width != 2 * source.height or source.width < size[0]:
            raise ValueError(f"{path}: expected a global 2:1 map of at least {size[0]} px, got {source.size}")
        print(f"{path.name}: {source.width} x {source.height}, {source.mode}")
        # Converting early also prevents Pillow from treating indexed PNG values as luminance.
        return source.convert(mode).resize(size, resample)


def encode_lights(source):
    # Separate the bright neutral lights from the blue basemap and its display pedestal.
    red = np.asarray(source.getchannel("R"), dtype=np.float32) / 255.0
    blue = np.asarray(source.getchannel("B"), dtype=np.float32) / 255.0
    signal = red - 0.9 * np.maximum(blue - red, 0.0)
    light = np.clip((signal - 0.065) / 0.86, 0.0, 1.0) ** 1.75
    return Image.fromarray(np.rint(light * 255.0).astype(np.uint8))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Cache directory for source files and MODIS tiles")
    parser.add_argument("output", type=Path)
    parser.add_argument("--width", type=int, choices=(4096, 8192), default=8192)
    parser.add_argument("--albedo", default="albedo.jpg", help="NASA Blue Marble Next Generation RGB")
    parser.add_argument("--clouds", default="cloud.tif", help="NASA global weather cloud opacity, black = clear")
    parser.add_argument("--lights", default="night.jpg", help="NASA Black Marble 2016")
    parser.add_argument("--elevation", default="elevation.jpg", help="NASA Blue Marble GEBCO elevation map")
    parser.add_argument("--water", default="water.png", help="Binary water mask, white = water")
    parser.add_argument("--fetch-water", action="store_true", help="Cache and mosaic NASA GIBS MODIS water tiles")
    parser.add_argument("--water-only", action="store_true", help="Prepare the water mosaic without reading the imagery")
    args = parser.parse_args()
    Image.MAX_IMAGE_PIXELS = SOURCE_IMAGE_LIMIT
    args.output.mkdir(parents=True, exist_ok=True)
    size = args.width, args.width // 2

    water_path = args.source / args.water
    if args.fetch_water and not water_path.is_file():
        mask = fetch_water(args.source / "modis-water-2015")
        mask.save(water_path, compress_level=3)
    if args.water_only:
        if not water_path.is_file():
            parser.error("Use --fetch-water or provide an existing mask")
        return

    albedo = read_map(args.source / args.albedo, size, "RGB")
    water = read_map(water_path, size, "L", Image.Resampling.BOX)
    clouds = read_map(args.source / args.clouds, size, "L")
    lights = encode_lights(read_map(args.source / args.lights, size, "RGB", Image.Resampling.BOX))
    elevation = read_map(args.source / args.elevation, size, "L", Image.Resampling.BOX)
    # The MODIS product labels Antarctica as water. Recover its land from the
    # co-registered NASA GEBCO land-elevation image (open ocean is zero).
    south = (0, size[1] * 5 // 6, *size)
    antarctic_land = elevation.crop(south).point(lambda value: 255 if value > 2 else 0)
    water.paste(ImageChops.subtract(water.crop(south), antarctic_land), south[:2])
    # Elevation is a visual land-relief index from the GEBCO map. Water has no relief.
    elevation = Image.composite(elevation, Image.new("L", size), Image.eval(water, lambda value: 255 - value))

    albedo.save(args.output / "T_Earth_Albedo.png", compress_level=3)
    # TGA avoids texture-import RGB infill on zero-altitude pixels.
    Image.merge("RGBA", (water, clouds, lights, elevation)).save(args.output / "T_Earth_DataPack.tga")
    print(f"Baked {size[0]} x {size[1]} RGB sRGB albedo and RGBA linear data pack")


if __name__ == "__main__":
    main()
