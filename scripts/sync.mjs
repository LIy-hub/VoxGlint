import { writeFile, rename } from "node:fs/promises";
import { execFileSync } from "node:child_process";
import { endpoint, normalize } from "../src/github.js";
async function latest() {
  if (process.argv.includes("--gh"))
    return JSON.parse(
      execFileSync("gh", ["api", "repos/LIy-hub/VoxGlint/releases/latest"], {
        encoding: "utf8",
      }),
    );
  const headers = { Accept: "application/vnd.github+json" };
  if (process.env.GITHUB_TOKEN)
    headers.Authorization = "Bearer " + process.env.GITHUB_TOKEN;
  const result = await fetch(endpoint, {
    headers,
    signal: AbortSignal.timeout(15000),
    redirect: "error",
  });
  if (!result.ok)
    throw Error("GitHub " + result.status + " · existing snapshot unchanged");
  return result.json();
}
const data = normalize(await latest());
await writeFile("release.json.tmp", JSON.stringify(data, null, 2) + "\n");
await rename("release.json.tmp", "release.json");
console.log(
  data.tag_name,
  data.assets.map((a) => a.name),
);
