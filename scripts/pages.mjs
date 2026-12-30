import { mediaFiles } from "./media.mjs";
import { fontFiles } from "./fonts.mjs";
import { cp, readFile, readdir } from "node:fs/promises";
// Only allow production files into the public Pages folder.
const allow = new Set([
  ".nojekyll",
  ...mediaFiles.map((file) => "assets/" + file),
  ...fontFiles.map((file) => "assets/fonts/" + file),
  "release.json",
  "interactions.js",
  "download.js",
  "github.js",
  "styles.css",
  "noscript.css",
  "bridge.css",
  "cinema.js",
  "assets/voxglint.svg",
]);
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
