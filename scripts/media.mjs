import { reelFiles } from "../src/reels.mjs";
import { structureFiles } from "../src/structures.mjs";
import { originals, widths } from "../src/photos.mjs";

// Local capture archives, temporary encodes and superseded art stay out of both builds.
export const mediaFiles = [
  "voxglint-180.png",
  "voxglint-48.png",
  "voxglint-share.png",
  "cinema/voxglint-film.mp4",
  "cinema/voxglint-film-mobile.mp4",
  ...reelFiles.map((name) => "cinema/" + name),
  ...structureFiles.map((name) => "structures/" + name),
  ...originals.flatMap(([id, source]) =>
    widths(source).map(
      (width) =>
        (source.startsWith("v033/") ? "" : "cinema/") +
        id +
        "-" +
        width +
        ".webp",
    ),
  ),
];
if (
  new Set(mediaFiles).size !== mediaFiles.length ||
  mediaFiles.some(
    (file) =>
      !/^(?:(?:cinema|structures)\/)?[a-z0-9-]+\.(png|webp|avif|mp4)$/.test(
        file,
      ),
  )
)
  throw Error("Duplicate or invalid media filename.");
