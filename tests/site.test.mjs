import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { readFile, access } from "node:fs/promises";
import { chromium, webkit, firefox } from "playwright";
import { AxeBuilder } from "@axe-core/playwright";
import { server } from "../server.mjs";
import { repo, endpoint, normalize, describe } from "../src/github.js";

const release = JSON.parse(await readFile("release.json", "utf8"));
const s = server();
let base;
before(async () => {
  await new Promise((resolve) => s.listen(0, "127.0.0.1", resolve));
  base = "http://127.0.0.1:" + s.address().port + "/";
});
after(() => s.close());
test("All relative links, files and fragment identifiers resolve in both languages", async () => {
  for (const lang of ["", "zh/"])
    for (const id of ["index", "gallery", "technology", "docs", "download"]) {
      const page = base + lang + id + ".html";
      const html = await (await fetch(page)).text();
      assert.equal(html.match(/<h1[ >]/g)?.length, 1);
      const ids = Array.from(html.matchAll(/ id="([^"]+)"/g), (m) => m[1]);
      assert.equal(new Set(ids).size, ids.length);
      for (const [, href] of html.matchAll(/(?:href|src)="([^"]+)"/g)) {
        const url = new URL(href, page);
        if (url.origin + "/" !== base) {
          assert.ok(
            url.href.startsWith(repo) ||
              url.href.startsWith("https://liy-hub.github.io/VoxGlint/"),
          );
          continue;
        }
        await access("dist" + url.pathname);
        if (url.hash)
          assert.ok(
            (await readFile("dist" + url.pathname, "utf8")).includes(
              'id="' + url.hash.slice(1) + '"',
            ),
            href,
          );
      }
      for (const [, set] of html.matchAll(/srcset="([^"]+)"/g))
        for (const file of set.split(", "))
          await access("dist" + new URL(file.split(" ")[0], page).pathname);
    }
});
test("Release validation rejects invalid targets, draft and prerelease builds", () => {
  assert.deepEqual(normalize(release), release);
  for (const change of [
    { prerelease: true },
    { draft: true },
    { html_url: "https://example.org/" },
    {
      assets: [
        {
          ...release.assets[0],
          state: "uploaded",
          browser_download_url: "javascript:alert(1)",
        },
      ],
    },
  ])
    assert.throws(() => normalize({ ...release, ...change }));
});
const engines = { chromium, firefox, webkit };
for (const name of (process.env.BROWSERS || "chromium").split(",")) {
  test(name + " interactions", async (t) => {
    const browser = await engines[name].launch();
    t.after(() => browser.close());
    const ctx = await browser.newContext({
      viewport: { width: 1440, height: 960 },
      reducedMotion: "reduce",
      hasTouch: true,
    });
    const p = await ctx.newPage();
    p.setDefaultTimeout(6000);
    const errors = [];
    p.on("pageerror", (e) => errors.push(e.message));
    p.on("response", (r) => {
      if (r.url().startsWith(base) && r.status() >= 400) errors.push(r.url());
    });
    let body = release,
      status = 200,
      count = 0;
    await p.route(endpoint, async (route) => {
      count++;
      await route.fulfill({
        status,
        json: body,
        headers: { "Access-Control-Allow-Origin": "*" },
      });
    });
    const visit = (path) => p.goto(base + path);
    const $ = (sel) => p.locator(sel);
    const width = (w) =>
      p.setViewportSize({ width: w, height: w <= 760 ? 812 : 960 });
    await t.test("Responsive layout, images and accessibility", async () => {
      const issues = [];
      for (const lang of ["", "zh/"])
        for (const key of [
          "index",
          "technology",
          "gallery",
          "download",
          "docs",
        ]) {
          await visit(lang + key + ".html");
          await p.evaluate(() =>
            Promise.all(
              Array.from(document.images)
                .filter((img) => img.src)
                .map((img) => {
                  img.loading = "eager";
                  return img.decode();
                }),
            ),
          );
          for (const w of [
            320, 375, 414, 760, 768, 900, 1024, 1280, 1440, 1920,
          ]) {
            await width(w);
            const delta = await p.evaluate(
              () => document.documentElement.scrollWidth - innerWidth,
            );
            if (delta > 1) issues.push([lang, key, w, delta]);
            if (key === "docs" || key === "download") {
              const ratio = await p
                .locator("caption")
                .evaluate((el) => [
                  el.offsetWidth / el.closest("table").offsetWidth,
                  el.offsetHeight,
                ]);
              if (ratio[0] < 0.9 || ratio[1] > 100)
                issues.push([lang, key, w, "table caption", ratio]);
            }
          }
          if (name === "chromium") {
            await width(lang ? 390 : 1366);
            const result = await new AxeBuilder({ page: p })
              .withTags(["wcag2a", "wcag2aa", "wcag21a", "wcag21aa"])
              .analyze();
            for (const v of result.violations)
              issues.push([
                lang,
                key,
                v.id,
                v.nodes.map((n) => n.target).slice(0, 3),
              ]);
          }
        }
      assert.deepEqual(issues, []);
    });
    await t.test(
      "Compare controls, keyboard, tap, mobile menu, switching language",
      async () => {
        await width(1440);
        await visit("");
        const r = $("#compare-range");
        await r.press("End");
        assert.equal(await r.inputValue(), "100");
        assert.equal(await $(".after-label").isVisible(), false);
        await r.press("Home");
        await r.press("ArrowRight");
        assert.equal(await r.inputValue(), "1");
        const b = await $("#compare").boundingBox();
        await p.mouse.move(b.x + b.width * 0.4, b.y + 145);
        await p.mouse.down();
        await p.mouse.move(b.x + b.width * 0.78, b.y + 145, { steps: 7 });
        await p.mouse.up();
        assert.ok(Math.abs(Number(await r.inputValue()) - 78) < 2);
        await width(390);
        await $("#compare").tap({ position: { x: 87, y: 109 } });
        assert.ok(Math.abs(Number(await r.inputValue()) - 25) < 2);
        await $("#menu-toggle").click();
        assert.ok(await $("#nav-links").isVisible());
        await p.keyboard.press("Escape");
        assert.equal(await $("#nav-links").isVisible(), false);
        await $("#menu-toggle").click();
        await $(".language").click();
        await p.waitForURL("**/zh/index.html");
        await $(".visual-note").click();
        await p.waitForURL("**/zh/gallery.html#west-bay");
        assert.ok(await r.isEnabled());
      },
    );
    await t.test(
      "Filtered lightbox navigation, focus return, docs sections",
      async () => {
        await width(1280);
        await visit("gallery.html");
        for (const category of ["sky", "light", "nether", "all", "water"]) {
          await $('[data-gallery-filter="' + category + '"]').click();
          const shots = await $(".gallery-card:visible").evaluateAll((nodes) =>
            nodes.map((n) => n.dataset.galleryCategory),
          );
          assert.ok(
            shots.length > 1 &&
              shots.every(
                (k) => category === "all" || k.split(" ").includes(category),
              ),
          );
        }
        const first = $(".gallery-card:visible").first();
        await first.click();
        await $("dialog[open]").waitFor();
        const src = await $("#gallery-preview").getAttribute("src");
        await p.keyboard.press("ArrowRight");
        assert.notEqual(await $("#gallery-preview").getAttribute("src"), src);
        await $("#gallery-prev").click();
        assert.equal(await $("#gallery-preview").getAttribute("src"), src);
        await p.keyboard.press("Escape");
        await $("dialog").waitFor({ state: "hidden" });
        await p.waitForFunction(() =>
          document.activeElement.matches(".gallery-card"),
        );
        await first.click();
        await $("#gallery-next").click();
        await $(".close-dialog").click();
        await $('.header a[href="docs.html"]').click();
        await p.waitForURL("**/docs.html");
        await $('.manual a[href="#help"]').click();
        await $("details summary").first().click();
        assert.equal(await $("details[open]").count(), 1);
      },
    );
    await t.test(
      "Rate limit, recovery, cache, version changes and missing files",
      async () => {
        await width(375);
        await p.evaluate(() => localStorage.clear());
        status = 403;
        await visit("download.html");
        const wait = () =>
          p.waitForFunction(() => !document.querySelector("#retry").disabled);
        await wait();
        assert.match(await $("#status").innerText(), /limited/);
        const initial = describe(release).primary;
        assert.equal(
          await $("#main-download").getAttribute("href"),
          initial?.browser_download_url || release.html_url,
        );
        status = 200;
        await $("#retry").click();
        await wait();
        assert.match(await $("#status").innerText(), /Latest/);
        const n = count;
        await p.reload();
        await wait();
        assert.equal(count, n);
        const tag = "v999.0.0";
        const assetName = "VoxGlint-" + tag + "-Windows-x64.zip";
        body = {
          ...release,
          tag_name: tag,
          html_url: repo + "/releases/tag/" + tag,
          assets: [
            {
              name: assetName,
              state: "uploaded",
              size: 1000,
              browser_download_url:
                repo + "/releases/download/" + tag + "/" + assetName,
            },
          ],
        };
        await $("#retry").click();
        await wait();
        assert.equal(await $("#tag").innerText(), tag);
        assert.ok(await $("#different").isVisible());
        assert.equal(
          await $("#main-download").getAttribute("href"),
          body.assets[0].browser_download_url,
        );
        assert.ok(await $("#hash").isHidden());
        body.assets = [];
        await $("#retry").click();
        await wait();
        assert.equal(
          await $("#main-download").getAttribute("href"),
          body.html_url,
        );
        assert.equal(await $("#files a").count(), 0);
        status = 500;
        await $("#retry").click();
        await wait();
        assert.match(await $("#status").innerText(), /unavailable/);
        assert.equal(await $("#tag").innerText(), tag);
      },
    );
    assert.deepEqual(errors, []);
  });
}
