import { test } from "node:test";
import { strict as assert } from "node:assert";
import { createHash } from "node:crypto";
import { readFile } from "node:fs/promises";
import { chromium, webkit } from "playwright";
import { server } from "../server.mjs";

test("All bilingual HTML uses the current stylesheet and script revisions", async () => {
  for (const lang of ["", "zh/"]) {
    for (const file of ["index", "docs", "download", "technology", "gallery"]) {
      const html = await readFile("dist/" + lang + file + ".html", "utf8");
      const assets = [
        ...html.matchAll(
          /(?:href|src)="(?:\.\.?\/)([\w-]+\.(?:css|js))([^"]*)"/g,
        ),
      ];
      assert.ok(assets.some(([, name]) => name === "styles.css"));
      for (const [, name, suffix] of assets) {
        const hash = createHash("sha256")
          .update(await readFile("dist/" + name))
          .digest("hex")
          .slice(0, 12);
        assert.equal(suffix, "?v=" + hash, lang + file + " " + name);
      }
    }
  }
});

for (const engine of [chromium, webkit]) {
  if (!(process.env.BROWSERS || "chromium").split(",").includes(engine.name()))
    continue;
  test(
    engine.name() +
      " mobile cover, delayed scripts, older viewport units and landscape",
    async (t) => {
      const s = server();
      await new Promise((resolve) => s.listen(0, "127.0.0.1", resolve));
      t.after(() => s.close());
      const base = "http://127.0.0.1:" + s.address().port + "/zh/";
      const browser = await engine.launch();
      t.after(() => browser.close());
      const p = await browser.newPage({
        viewport: { width: 361, height: 628 },
        isMobile: true,
        hasTouch: true,
        reducedMotion: "reduce",
      });
      p.setDefaultTimeout(6500);
      const errors = [];
      p.on("pageerror", (err) => errors.push(err.message));
      await p.addInitScript(() => {
        Object.hasOwn = undefined;
        const match = window.matchMedia.bind(window);
        window.matchMedia = (q) => {
          const media = match(q);
          Object.defineProperty(media, "addEventListener", {
            value: undefined,
          });
          return media;
        };
      });
      await p.route(/\.css\?/, async (route) => {
        const response = await route.fetch();
        const body = (await response.text())
          .replace(/(\d)(?:svh|dvh|cqi)/g, "$1unknownunit")
          .replaceAll(":has(", ":unknown(");
        await route.fulfill({ response, body });
      });
      let release;
      const gate = new Promise((resolve) => {
        release = resolve;
      });
      await p.route(/\.js\?/, async (route) => {
        await gate;
        await route.continue();
      });
      const box = (selector) => p.locator(selector).first().boundingBox();
      await p.goto(base, { waitUntil: "commit" });
      try {
        await p.waitForSelector(".hero .watch");
        await p.waitForFunction(
          () =>
            getComputedStyle(document.querySelector(".hero")).display ===
            "grid",
        );
        assert.deepEqual(await box(".hero"), {
          x: 0,
          y: 0,
          width: 361,
          height: 628,
        });
        assert.equal(await p.locator(".header nav").isVisible(), false);
      } finally {
        release();
      }
      await p.waitForLoadState("domcontentloaded");
      assert.deepEqual(await box(".hero"), {
        x: 0,
        y: 0,
        width: 361,
        height: 628,
      });
      assert.deepEqual(await box(".poster img"), await box(".reel"));
      assert.equal(await p.locator(".mobile-menu .ico:visible").count(), 1);
      const copy = await box(".hero-copy");
      assert.ok(
        copy.x > 16 && copy.y + copy.height < (await box(".transport")).y,
      );
      assert.ok((await box(".exhibit")).height >= 550);
      await p.setViewportSize({ width: 568, height: 320 });
      await p.locator(".mobile-menu").tap();
      await p.waitForSelector(".header .compact");
      const button = await box(".header .compact");
      assert.ok(button.y + button.height <= 320);
      assert.equal(await p.locator(".mobile-menu .ico:visible").count(), 1);
      await p.goto(base + "gallery.html");
      await p.locator(".gallery-card").first().tap();
      await p.waitForFunction(
        () => document.querySelector("#gallery-preview").naturalWidth > 0,
      );
      const dialog = await box("dialog[open]");
      assert.ok(dialog.y >= 0 && dialog.y + dialog.height <= 320.5);
      await p.setViewportSize({ width: 320, height: 700 });
      await p.goto(base + "docs.html");
      assert.ok((await box("thead th:nth-child(2)")).width > 40);
      assert.equal(
        await p.evaluate(() => document.documentElement.scrollWidth),
        320,
      );
      assert.deepEqual(errors, []);
    },
  );
}
