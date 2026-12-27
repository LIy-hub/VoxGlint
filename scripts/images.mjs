import sharp from "sharp";
import { mkdir, readFile, writeFile } from "node:fs/promises";

import { join } from "node:path";
import { createHash } from "node:crypto";
import { originals, widths } from "../src/photos.mjs";
const { SHOTS: shots, PROMO: promo } = process.env;
if (!shots || !promo)
  throw Error("Set SHOTS and PROMO to the capture directories");
await mkdir("media", { recursive: true });
const catalog = [];
for (const [id, source] of originals) {
  const recent = typeof source === "number";
  const filename = recent
    ? `ScreenShot${String(source).padStart(5, "0")}.png`
    : source + ".jpg";
  const buffer = await readFile(join(recent ? shots : promo, filename));
  const { width, height } = await sharp(buffer).metadata();
  if (width !== widths(source).at(-1))
    throw Error("Unexpected resolution: " + filename);
  catalog.push({
    id,
    folder: recent ? "Shot 1227" : "promo/assets",
    filename,
    width,
    height,
    sha256: createHash("sha256").update(buffer).digest("hex"),
  });
  for (const w of widths(source)) {
    await sharp(buffer)
      .resize({ width: w, withoutEnlargement: true })
      .webp({ quality: w === width ? 92 : 84, effort: 5 })
      .toFile(`media/${id}-${w}.webp`);
  }
}
await writeFile("sources.json", JSON.stringify(catalog, null, 2) + "\n");
