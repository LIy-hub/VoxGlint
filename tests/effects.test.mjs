import { test } from "node:test";
import assert from "node:assert/strict";
import { chromium } from "playwright";
import { server } from "../server.mjs";
if ((process.env.BROWSERS || "chromium").includes("chromium"))
  test("Official mark, motion on activation, off-screen pause and reduced motion", async (t) => {
    const s = server();
    await new Promise((r) => s.listen(0, "127.0.0.1", r));
    t.after(() => s.close());
    const browser = await chromium.launch();
    t.after(() => browser.close());
    const page = await browser.newPage({
      reducedMotion: "no-preference",
      viewport: { width: 1440, height: 940 },
    });
    page.setDefaultTimeout(4500);
    const base = "http://127.0.0.1:" + s.address().port + "/";
    await page.goto(base);
    const marks = await page
      .locator(".brand-mark img")
      .evaluateAll((nodes) => nodes.map((n) => [n.src, n.naturalWidth]));
    assert.deepEqual(marks, [
      [base + "assets/voxglint.svg", 128],
      [base + "assets/voxglint.svg", 128],
    ]);
    await page.waitForFunction(
      () => document.querySelector(".reel")?.currentTime > 0,
    );
    await page
      .locator("#compare")
      .evaluate((el) =>
        el.scrollIntoView({ behavior: "instant", block: "center" }),
      );
    await page.waitForFunction(() => document.querySelector(".reel").paused);
    const dir = () => page.locator(".compare").getAttribute("data-direction");
    const sweep = () =>
      page
        .locator(".handle")
        .evaluate((n) => getComputedStyle(n, "::after").animationName);
    await page.mouse.move(900, 400);
    await page.mouse.down();
    assert.equal(await dir(), "right");
    assert.equal(await sweep(), "glint");
    await page.mouse.move(660, 400);
    assert.equal(await sweep(), "glint-back");
    await page.mouse.up();
    await page.waitForFunction(
      () => !document.querySelector(".compare").dataset.direction,
    );
    await page.emulateMedia({ reducedMotion: "reduce" });
    await page.locator("#compare-range").press("ArrowRight");
    assert.equal(await dir(), null);
    assert.equal(await sweep(), "none");
    await page.emulateMedia({ reducedMotion: "no-preference" });
    await page.goto(base + "zh/gallery.html");
    await page.locator('[data-gallery-filter="light"]').click();
    await page.locator(".glint").waitFor();
    await page.waitForFunction(
      () =>
        !document.querySelector(".glint") &&
        document.getAnimations().length === 0,
    );
  });
