import { cp, readFile, mkdir, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { pages } from "../src/pages.mjs";
import { normalize } from "../src/github.js";
const release = normalize(JSON.parse(await readFile("release.json", "utf8")));
await mkdir("dist/zh", { recursive: true });
await writeFile("dist/release.json", JSON.stringify(release, null, 2) + "\n");
// Keep previous-release artwork out of the local preview.
for (const file of [
  "cinema",
  "voxglint-180.png",
  "voxglint-48.png",
  ...["falls", "beneath"].flatMap((id) =>
    [640, 1120, 1920, 2560].map((width) => id + "-" + width + ".webp"),
  ),
])
  await cp(join("media", file), join("dist/assets", file), { recursive: true });
await cp("src/voxglint.svg", "dist/assets/voxglint.svg");
for (const file of [
  "styles.css",
  "bridge.css",
  "cinema.js",
  "interactions.js",
  "github.js",
  "download.js",
])
  await cp("src/" + file, "dist/" + file);
for (const lang of ["", "zh/"]) {
  for (const [id, html] of pages(Boolean(lang), release)) {
    await writeFile(`dist/${lang}${id}.html`, html.replace(/[ \t]+$/gm, ""));
  }
}

await writeFile("dist/.nojekyll", "");
