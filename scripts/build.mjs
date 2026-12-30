import { mediaFiles } from "./media.mjs";
import { createHash } from "node:crypto";
import { createReadStream } from "node:fs";
import { cp, readFile, mkdir, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { fontFiles, fontFaces } from "./fonts.mjs";
import { nightStyles } from "../src/appearance.mjs";
import { pages } from "../src/pages.mjs";
import { normalize } from "../src/github.js";
const release = normalize(JSON.parse(await readFile("release.json", "utf8")));
await mkdir("dist/zh", { recursive: true });
await writeFile("dist/release.json", JSON.stringify(release, null, 2) + "\n");
for (const file of mediaFiles)
  await cp(join("media", file), join("dist/assets", file));
await cp("src/voxglint.svg", "dist/assets/voxglint.svg");
const revisions = new Map();
const version = (bytes) =>
  createHash("sha256").update(bytes).digest("hex").slice(0, 12);
await mkdir("dist/assets/fonts", { recursive: true });
for (const file of fontFiles) {
  const data = await readFile("media/fonts/" + file);
  const path = "assets/fonts/" + file;
  revisions.set(path, version(data));
  await writeFile("dist/" + path, data);
}
for (const file of [
  "styles.css",
  "noscript.css",
  "bridge.css",
  "cinema.js",
  "interactions.js",
  "github.js",
  "download.js",
]) {
  const source = await readFile("src/" + file);
  let bytes = source;
  if (file.endsWith(".css")) {
    // Keep selectors and declaration boundaries intact while removing indentation.
    let css = source.toString("utf8");
    if (file === "styles.css") css += nightStyles + fontFaces(revisions);
    bytes = Buffer.from(css.replace(/^[ \t]+/gm, ""));
  }
  revisions.set(file, version(bytes));
  await writeFile("dist/" + file, bytes);
}
// A new edit must not seek into a previously cached byte range.
for (const name of ["voxglint-film.mp4", "voxglint-film-mobile.mp4"]) {
  const file = "assets/cinema/" + name;
  const hash = createHash("sha256");
  for await (const data of createReadStream(join("dist", file)))
    hash.update(data);
  revisions.set(file, hash.digest("hex").slice(0, 12));
}
for (const lang of ["", "zh/"]) {
  for (const [id, html] of pages(Boolean(lang), release)) {
    await writeFile(
      `dist/${lang}${id}.html`,
      html
        .replace(/[ \t]+$/gm, "")
        .replace(
          /(href|src|data-mobile-src)="(\.\.?\/)([A-Za-z0-9\/-]+\.(?:js|css|mp4|woff2))"/g,
          (tag, attr, base, file) =>
            revisions.has(file)
              ? `${attr}="${base}${file}?v=${revisions.get(file)}"`
              : tag,
        ),
    );
  }
}

await writeFile("dist/.nojekyll", "");
