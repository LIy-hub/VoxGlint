import { cp, readFile, readdir } from "node:fs/promises";
import { originals, widths } from "../src/photos.mjs";
// Only allow production files into the public Pages folder.
const allow = new Set([
  ".nojekyll",
  "release.json",
  "interactions.js",
  "download.js",
  "github.js",
  "styles.css",
  "noscript.css",
  "bridge.css",
  "cinema.js",
  "assets/cinema/voxglint-film.mp4",
  "assets/cinema/voxglint-film-mobile.mp4",
  "assets/voxglint.svg",
  "assets/voxglint-48.png",
  "assets/voxglint-180.png",
]);
for (const scene of ["inlet", "coast", "grove"])
  for (const ratio of ["wide", "tall"])
    for (const ext of ["webp", "mp4"])
      allow.add("assets/cinema/" + scene + "-" + ratio + "." + ext);
for (const [id, source] of originals)
  for (const w of widths(source))
    allow.add(
      `assets/${source.startsWith("v033/") ? "" : "cinema/"}${id}-${w}.webp`,
    );
for (const prefix of ["", "zh/"])
  for (const p of ["index", "download", "docs", "technology", "gallery"])
    allow.add(prefix + p + ".html");
const files = async (dir) =>
  (await readdir(dir, { recursive: true, withFileTypes: true }))
    .filter((d) => d.isFile())
    .map((d) =>
      (d.parentPath + "/" + d.name).replaceAll("\\", "/").slice(dir.length + 1),
    );
for (const f of await files("dist"))
  if (!allow.has(f)) throw Error("Unexpected output " + f);
for (const f of allow) {
  const data = await readFile("dist/" + f);
  if (
    /\.(html|js|css)$/.test(f) &&
    /(?:[A-Z]:[\\/]|127\.0\.0\.1|localhost|gh[pousr]_[\w]{30})/i.test(
      data.toString().replaceAll(/https?:\/\//gi, ""),
    )
  )
    throw Error("Check public URLs: " + f);
}
for (const f of allow) await cp("dist/" + f, "docs/" + f);
for (const f of await files("docs"))
  if (!allow.has(f)) throw Error("Stale public output " + f);
console.log(allow.size + " production files staged in docs/");
