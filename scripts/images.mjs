import sharp from "sharp";
import { mkdir, readFile, writeFile } from "node:fs/promises";

import { join } from "node:path";
import { createHash } from "node:crypto";
import { originals, widths, heightOf } from "../src/photos.mjs";
const { SHOTS: shots, PROMO: promo, V033_SHOTS: falls } = process.env;
const onlyNew = process.argv.includes("--v033-only");
if (!falls || (!onlyNew && (!shots || !promo)))
  throw Error("Set V033_SHOTS and, for a full rebuild, SHOTS and PROMO");
const existing = onlyNew
  ? JSON.parse(await readFile("sources.json", "utf8"))
  : [];
await mkdir("media", { recursive: true });
const catalog = [];
for (const [id, source] of originals) {
  const recent = typeof source === "number";
  const v033 = !recent && source.startsWith("v033/");
  if (onlyNew && !v033) {
    const previous = existing.find((entry) => entry.id === id);
    if (!previous) throw Error("Missing source record for " + id);
    catalog.push(previous);
    continue;
  }
  const filename = recent
    ? `ScreenShot${String(source).padStart(5, "0")}.png`
    : v033
      ? source.slice(5) + ".png"
      : source + ".jpg";
  const buffer = await readFile(
    join(recent ? shots : v033 ? falls : promo, filename),
  );
  const { width, height } = await sharp(buffer).metadata();
  if (width !== widths(source).at(-1) || height !== heightOf(source))
    throw Error("Unexpected resolution: " + filename);
  catalog.push({
    id,
    folder: recent ? "Shot 1227" : v033 ? "VoxGlint 0.33.0" : "promo/assets",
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
