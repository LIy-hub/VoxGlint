import { test } from "node:test";
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { chromium, firefox, webkit } from "playwright";
import { server } from "../server.mjs";
import { repo, describe, size } from "../src/github.js";
import { mac } from "../src/mac.mjs";

const release = JSON.parse(await readFile("release.json", "utf8"));
const zip = repo + "/releases/download/" + mac.tag + "/" + mac.file;
const checksum = zip + ".sha256";
const win = describe(release).primary?.browser_download_url || release.html_url;
test("Mac preview links and verification stay separate from the Windows snapshot", async () => {
  assert.ok(!JSON.stringify(release).includes(mac.tag));
  for (const lang of ["", "zh/"]) {
    const html = await readFile("dist/" + lang + "download.html", "utf8");
    const docs = await readFile("dist/" + lang + "docs.html", "utf8");
    const panel = html.match(/<aside id="mac-panel"[\s\S]*?<\/aside>/)[0];
    const guide = docs.match(/<section id="macos"[\s\S]*?<\/section>/)[0];
    for (const entry of [panel, guide]) {
      assert.ok(entry.includes('href="' + checksum + '"'));
      assert.ok(entry.includes(mac.digest));
      assert.doesNotMatch(
        entry,
        /SHA256SUMS|releases\/latest|Windows-x64|暂未开放|Public download pending/,
      );
      for (const detail of ["M1 Pro", "ad hoc", "App Sandbox", "Development"])
        assert.ok(entry.includes(detail));
    }
    assert.ok(panel.includes('href="' + zip + '"'));
    assert.ok(
      panel.includes('href="' + repo + "/releases/tag/" + mac.tag + '"'),
    );
    assert.ok(panel.includes(size(mac.bytes)));
    for (const part of [
      "macOS 14",
      "26.2",
      "Java 25",
      "0.19.5",
      "voxglint-0.33.0.jar",
      "Mac/",
      "Start.command",
      "39182",
      'shasum -a 256 "' + mac.file + '"',
    ])
      assert.ok(guide.includes(part), part);
    for (const id of ["index", "technology", "gallery"]) {
      const page = await readFile("dist/" + lang + id + ".html", "utf8");
      assert.ok(page.includes('href="download.html#macos"'));
      assert.ok(page.includes('href="download.html#windows"'));
    }
  }
});

for (const name of (process.env.BROWSERS || "chromium").split(",")) {
  test(
    name + " platform switch, history, language, checksums and guides",
    async (t) => {
      const service = server();
      await new Promise((r) => service.listen(0, "127.0.0.1", r));
      t.after(() => service.close());
      const base = "http://127.0.0.1:" + service.address().port + "/";
      const engine = await { chromium, firefox, webkit }[name].launch();
      t.after(() => engine.close());
      const opts = {
        viewport: { width: 361, height: 628 },
        reducedMotion: "reduce",
        hasTouch: true,
        ...(name === "firefox" ? {} : { isMobile: true }),
      };
      const page = await engine.newPage(opts);
      page.setDefaultTimeout(5500);
      const $ = (sel) => page.locator(sel);
      const verify = async (isMac) => {
        const current = isMac ? "#macos" : "#windows";
        await $(
          '.platforms [href="' + current + '"][aria-current="location"]',
        ).waitFor();
        assert.equal(await $(".platforms [aria-current]").count(), 1);
        assert.equal(await $("#mac-download").isVisible(), isMac);
        assert.equal(await $("#main-download").isVisible(), !isMac);
        assert.equal(await $(".mac-quick").isVisible(), isMac);
        assert.equal(await $(".win-quick").isVisible(), !isMac);
        assert.equal(await $(".mac-copy").isVisible(), isMac);
        assert.equal(await $(".windows-copy").isVisible(), !isMac);
        assert.equal(
          await $(isMac ? "#mac-download" : "#main-download").getAttribute(
            "href",
          ),
          isMac ? zip : win,
        );
        assert.equal(
          await $('.header .nav-center a[href^="docs.html"]').getAttribute(
            "href",
          ),
          "docs.html" + (isMac ? "#macos" : "#install"),
        );
        assert.equal(
          await page.evaluate(
            () => document.documentElement.scrollWidth <= innerWidth + 1,
          ),
          true,
        );
      };
      await page.goto(base + "zh/download.html");
      await verify(false);
      await $('.platforms [href="#macos"]').tap();
      await verify(true);
      assert.ok(
        (await $(".download-intro .eyebrow").boundingBox()).y >=
          (await $(".header").boundingBox()).height,
      );
      await $('.platforms [href="#windows"]').tap();
      await verify(false);
      await page.goBack();
      await verify(true);
      await page.goForward();
      await verify(false);
      await page.goBack();
      await verify(true);
      await $("#menu-toggle").tap();
      await $(".language").tap();
      await page.waitForURL(base + "download.html#macos");
      await verify(true);
      await $("#mac-hash summary").tap();
      assert.equal(await $("#mac-hash-value").innerText(), mac.digest);
      for (const width of [320, 390, 768, 900, 1024, 1440]) {
        await page.setViewportSize({ width, height: 760 });
        await verify(true);
        assert.ok(
          await $("#mac-hash-value").evaluate(
            (el) => el.scrollWidth <= el.clientWidth + 1,
          ),
        );
      }
      await $("#mac-hash a").click();
      await page.waitForURL(base + "docs.html#mac-verify");
      assert.ok(
        (await $("#mac-verify").boundingBox()).y >=
          (await $(".header").boundingBox()).height - 1,
      );
      assert.equal(
        await $(".header .compact").getAttribute("href"),
        "download.html#macos",
      );
      await $(".header .compact").click();
      await verify(true);
      await $('#mac-panel a[href="docs.html#macos"]').click();
      await page.waitForURL(base + "docs.html#macos");
      await $('.manual [href="#macos"][aria-current="location"]').waitFor();
      const plain = await engine.newPage({ ...opts, javaScriptEnabled: false });
      await plain.goto(base + "zh/download.html#macos");
      assert.ok(await plain.locator("#mac-download").isVisible());
      await plain.locator('.platforms [href="#windows"]').click();
      assert.ok(await plain.locator("#main-download").isVisible());
      assert.ok(await plain.locator("#mac-panel").isHidden());
    },
  );
}
