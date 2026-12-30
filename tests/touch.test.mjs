import { test } from "node:test";
import { strict as assert } from "node:assert";
import { chromium } from "playwright";
import { photos } from "../src/photos.mjs";
import { server } from "../server.mjs";
if ((process.env.BROWSERS || "chromium").includes("chromium"))
  test("Mobile gestures, gallery swipe, offline HTML and loading budgets", async (t) => {
    const s = server();
    await new Promise((resolve) => s.listen(0, "127.0.0.1", resolve));
    t.after(() => s.close());
    const base = "http://127.0.0.1:" + s.address().port + "/";
    const browser = await chromium.launch();
    t.after(() => browser.close());
    const p = await browser.newPage({
      viewport: { width: 390, height: 840 },
      deviceScaleFactor: 2,
      isMobile: true,
      hasTouch: true,
      reducedMotion: "reduce",
    });
    p.setDefaultTimeout(5000);
    const session = await p.context().newCDPSession(p);
    async function swipe(x, y, dx, dy) {
      const dispatch = (type, points) =>
        session.send("Input.dispatchTouchEvent", { type, touchPoints: points });
      await dispatch("touchStart", [{ x, y }]);
      for (let i = 1; i <= 8; i++)
        await dispatch("touchMove", [
          { x: x + (dx * i) / 8, y: y + (dy * i) / 8 },
        ]);
      await new Promise((resolve) => setTimeout(resolve, 95));
      await dispatch("touchEnd", []);
    }
    await p.goto(base + "zh/");
    const bytes = await p.evaluate(async () => {
      await Promise.all(
        Array.from(document.images)
          .filter((i) => i.src && i.loading !== "lazy")
          .map((i) => i.decode()),
      );
      return performance
        .getEntriesByType("resource")
        .reduce(
          (sum, it) => sum + it.transferSize,
          performance.getEntriesByType("navigation")[0].transferSize,
        );
    });
    t.diagnostic(
      "Mobile 390px @2x bytes with portrait poster, reduced motion " + bytes,
    );
    assert.ok(bytes < 600000);
    const r = p.locator("#compare-range");
    const scrollCompare = () =>
      p
        .locator("#compare")
        .evaluate((el) =>
          el.scrollIntoView({ block: "center", behavior: "instant" }),
        );
    await scrollCompare();
    const box = await p.locator("#compare").boundingBox();
    await swipe(box.x + 110, box.y + 130, 160, 0);
    assert.ok(Number(await r.inputValue()) > 70);
    const feature = p.locator(".exhibit");
    await feature.evaluate((el) =>
      el.scrollIntoView({ block: "center", behavior: "instant" }),
    );
    const featureBox = await feature.boundingBox();
    const activeTab = p.locator('.scene-tabs button[aria-pressed="true"]');
    const items = await p.locator(".scene-tabs button").allTextContents();
    assert.equal(await activeTab.textContent(), items[0]);
    await swipe(260, featureBox.y + 145, -170, 2);
    assert.equal(await activeTab.textContent(), items[1]);
    await swipe(90, featureBox.y + 145, 190, -8);
    assert.equal(await activeTab.textContent(), items[0]);
    const before = await p.evaluate(() => scrollY);
    await swipe(90, featureBox.y + 165, 1, -134);
    await p.waitForFunction((y) => scrollY > y, before);
    assert.equal(await activeTab.textContent(), items[0]);
    await p.goto(base + "gallery.html");
    await p.locator(".gallery-card").first().tap();
    await p.waitForFunction(
      () => document.querySelector("#gallery-preview").naturalWidth > 0,
    );
    const rect = await p.locator("#gallery-preview").boundingBox();
    await swipe(rect.x + 230, rect.y + 50, -143, 2);
    assert.equal(
      await p.locator("#number").innerText(),
      "2 / " + photos.length,
    );
    await p.locator(".close-dialog").tap();
    await p.goto(base + "zh/");
    await scrollCompare();
    const initialY = await p.evaluate(() => scrollY);
    const previous = await r.inputValue();
    await swipe(box.x + 40, box.y + 140, 2, -107);
    await p.waitForFunction((y) => scrollY > y, initialY);
    assert.equal(await r.inputValue(), previous);
    const staticPage = await browser.newPage({
      javaScriptEnabled: false,
      viewport: { width: 320, height: 740 },
    });
    await staticPage.goto(base + "zh/download.html");
    assert.ok(await staticPage.locator("#main-download").isVisible());
    assert.ok(await staticPage.locator(".header nav").isVisible());
    assert.equal(await staticPage.locator("#retry").count(), 0);
  });
