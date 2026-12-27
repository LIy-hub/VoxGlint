import { test } from "node:test";
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { normalize, describe, repo } from "../src/github.js";
const release = normalize(JSON.parse(await readFile("release.json", "utf8")));
test("version JSON and both static download pages match validated snapshot", async () => {
  assert.deepEqual(
    JSON.parse(await readFile("dist/release.json", "utf8")),
    release,
  );
  const primary = describe(release).primary;
  for (const prefix of ["", "zh/"]) {
    const html = await readFile("dist/" + prefix + "download.html", "utf8");
    assert.ok(html.includes('id="tag">' + release.tag_name));
    assert.ok(
      html.includes(
        'id="main-download" href="' +
          (primary?.browser_download_url || release.html_url) +
          '"',
      ),
    );
    assert.ok(html.includes(repo + "/releases/latest"));
    assert.doesNotMatch(
      html,
      /api\.github\.com|id="retry"|src="(?:\.\.\/|\.\/)?download\.js"/,
    );
    assert.doesNotMatch(
      html,
      /GitHub 请求受限|Checking GitHub|正在核对 GitHub/,
    );
  }
  const script = await readFile("dist/download.js", "utf8");
  assert.doesNotMatch(script, /fetch\s*\(|api\.github\.com|localStorage/);
});
test("reject draft, prerelease and invalid download hosts", () => {
  assert.throws(() => normalize({ ...release, draft: true }));
  assert.throws(() => normalize({ ...release, prerelease: true }));
  assert.throws(() =>
    normalize({
      ...release,
      assets: [
        {
          name: "oops.zip",
          size: 0,
          state: "uploaded",
          browser_download_url: "https://wrong.example/oops.zip",
        },
      ],
    }),
  );
});
