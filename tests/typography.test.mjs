import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { readFile, readdir } from "node:fs/promises";
import test from "node:test";
import { chromium, firefox, webkit } from "playwright";
import coverage from "../media/fonts/headings.json" with { type: "json" };
import { fontFiles } from "../scripts/fonts.mjs";
import { server } from "../server.mjs";

test("Self-hosted web type covers the current Chinese headings and carries its licenses", async () => {
  const styles = await readFile("dist/styles.css", "utf8");
  const initial = new Set(),
    other = new Set();
  for (const f of await readdir("dist/zh")) {
    if (!f.endsWith(".html")) continue;
    const html = await readFile("dist/zh/" + f, "utf8");
    assert.doesNotMatch(html, /独立渲染器项目 · 非 Minecraft 官方项目/);
    assert.match(html, /href="docs\.html#legal"/);
    for (const match of html.matchAll(/<h([123])\b[^>]*>([\s\S]*?)<\/h\1>/g)) {
      const label = match[2].replace(/<[^>]*>/g, "");
      for (const c of label)
        if (c.codePointAt(0) >= 0x3000)
          (f === "index.html" ? initial : other).add(c);
    }
  }
  for (const c of initial) other.delete(c);
  const sorted = (s) => [...s].sort().join("");
  assert.deepEqual(
    coverage,
    {
      "NotoSansSC-Headline.woff2": sorted(initial),
      "NotoSansSC-Sections.woff2": sorted(other),
    },
    "Regenerate the Chinese font subsets following README.md after editing headings.",
  );
  for (const file of fontFiles) {
    const bytes = await readFile("dist/assets/fonts/" + file);
    assert.deepEqual(bytes, await readFile("media/fonts/" + file));
    if (file.endsWith(".woff2")) {
      assert.equal(bytes.toString("ascii", 0, 4), "wOF2");
      const revision = createHash("sha256")
        .update(bytes)
        .digest("hex")
        .slice(0, 12);
      assert.ok(styles.includes("./assets/fonts/" + file + "?v=" + revision));
    } else
      assert.match(bytes.toString(), /SIL Open Font License, Version 1\.1/i);
  }
});
for (const name of (process.env.BROWSERS || "chromium").split(",")) {
  test(
    name +
      " web fonts stay local, load by language and leave room for mobile controls",
    async (t) => {
      const service = server();
      await new Promise((r) => service.listen(0, "127.0.0.1", r));
      t.after(() => service.close());
      const base = "http://127.0.0.1:" + service.address().port + "/";
      const b = await { chromium, firefox, webkit }[name].launch();
      t.after(() => b.close());
      for (const lang of ["", "zh/"]) {
        const p = await b.newPage({
          viewport: { width: 320, height: 620 },
          reducedMotion: "reduce",
          hasTouch: true,
          ...(name === "firefox" ? {} : { isMobile: true }),
        });
        p.setDefaultTimeout(8000);
        const got = new Set();
        let release;
        const gate = new Promise((r) => (release = r));
        await p.route(/\.woff2/, async (route) => {
          got.add(route.request().url());
          await gate;
          await route.continue();
        });
        await p.goto(base + lang, { waitUntil: "domcontentloaded" });
        const measure = () =>
          p.evaluate(() => {
            const btn = document
              .querySelector(".hero-actions .button")
              .getBoundingClientRect();
            const play = document
              .querySelector(".hero-actions .watch")
              .getBoundingClientRect();
            return {
              top: btn.top,
              sameRow:
                Math.abs(btn.top + btn.bottom - (play.top + play.bottom)) <= 2,
              fits:
                document.documentElement.scrollWidth <= innerWidth + 1 &&
                btn.right < play.left &&
                play.right <= innerWidth,
            };
          });
        const before = await measure();
        release();
        // WebKit can settle the Latin preload before layout requests
        // the Chinese heading subset. Observe the actual CSS requests
        // without forcing a font download via document.fonts.load().
        await p.waitForFunction((chinese) => {
          const loaded = Array.from(document.fonts)
            .filter((face) => face.status === "loaded")
            .map((face) => face.family.replaceAll('"', ""));
          return (
            loaded.includes("Geist Web") &&
            (!chinese || loaded.includes("Noto SC Display"))
          );
        }, Boolean(lang));
        await p.evaluate(() => document.fonts.ready);
        const after = await measure();
        assert.ok(
          before.fits && before.sameRow && after.fits && after.sameRow,
          JSON.stringify({ lang, before, after }),
        );
        assert.ok(Math.abs(after.top - before.top) < 2);
        const loaded = await p.evaluate(() =>
          Array.from(document.fonts)
            .filter((f) => f.status === "loaded")
            .map((f) => f.family.replaceAll('"', "")),
        );
        assert.ok(loaded.includes("Geist Web"));
        assert.equal(loaded.includes("Noto SC Display"), Boolean(lang));
        assert.ok(
          [...got].every((url) => url.startsWith(base + "assets/fonts/")),
        );
        assert.deepEqual(
          [...got].map((url) => new URL(url).pathname.split("/").pop()).sort(),
          lang
            ? ["Geist-Latin.woff2", "NotoSansSC-Headline.woff2"]
            : ["Geist-Latin.woff2"],
        );
        await p.goto(base + lang + "gallery.html");
        await p.evaluate(() => document.fonts.ready);
        assert.equal(
          [...got].some((url) => url.includes("NotoSansSC-Sections.woff2")),
          Boolean(lang),
        );
        await p.goto(base + lang + "download.html#macos");
        await p.evaluate(() => document.fonts.ready);
        for (const w of [320, 361, 390, 430]) {
          await p.setViewportSize({ width: w, height: 780 });
          const fits = await p.evaluate(
            () =>
              document.documentElement.scrollWidth <= innerWidth + 1 &&
              Array.from(document.querySelectorAll(".mac-copy .term")).every(
                (el) =>
                  el.getClientRects().length === 1 &&
                  el.getBoundingClientRect().right <= innerWidth + 1,
              ),
          );
          assert.ok(fits, lang + " macOS version wraps at " + w);
        }
        await p.close();
      }
    },
  );
}
