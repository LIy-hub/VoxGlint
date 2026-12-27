import { cp, readFile, mkdir, writeFile } from "node:fs/promises";
import { pages } from "../src/pages.mjs";
import { normalize } from "../src/github.js";
const release = normalize(JSON.parse(await readFile("release.json", "utf8")));
await mkdir("dist/zh", { recursive: true });
await writeFile("dist/release.json", JSON.stringify(release, null, 2) + "\n");
await cp("media", "dist/assets", { recursive: true });
await cp("src/voxglint.svg", "dist/assets/voxglint.svg");
for (const file of [
  "styles.css",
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
