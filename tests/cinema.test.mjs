import { test } from "node:test";
import assert from "node:assert/strict";
import { once } from "node:events";
import { chromium, firefox, webkit } from "playwright";
import { server } from "../server.mjs";

for (const name of (process.env.BROWSERS || "chromium").split(",")) {
  test(name + " · 0.33.0 reels and Afterlight playback", async (t) => {
    const service = server();
    service.listen(0, "127.0.0.1");
    await once(service, "listening");
    t.after(() => service.close());
    const browser = await { chromium, firefox, webkit }[name].launch();
    t.after(() => browser.close());
    const page = await browser.newPage({
      viewport: { width: 1366, height: 768 },
      reducedMotion: "reduce",
    });
    page.setDefaultTimeout(8500);
    const errors = [],
      movies = [];
    page.on("pageerror", (err) => errors.push(err.message));
    page.on("response", (r) => {
      if (r.status() >= 400) errors.push(r.url());
    });
    page.on("request", (r) => {
      if (new URL(r.url()).pathname.endsWith(".mp4")) movies.push(r.url());
    });
    await page.goto("http://127.0.0.1:" + service.address().port + "/zh/");
    assert.equal(movies.length, 0);
    await page.locator(".playback").click();
    const waitReel = (id) =>
      page.waitForFunction((id) => {
        const v = document.querySelector(".reel:last-of-type");
        return (
          v.currentSrc.includes(id) && v.muted && !v.paused && v.currentTime > 0
        );
      }, id);
    await waitReel("wilds-wide");
    await page.locator(".next").click();
    await waitReel("nether-wide");
    await page.locator(".playback").click();
    await page.locator(".next").click();
    assert.equal(await page.locator("#counter").textContent(), "03");
    assert.ok(
      await page
        .locator(".reel")
        .last()
        .evaluate((v) => v.paused),
    );
    await page.setViewportSize({ width: 390, height: 844 });
    await page.locator(".playback").click();
    await waitReel("orrery-tall");
    assert.ok(!movies.some((url) => url.includes("voxglint-film")));
    await page.locator(".watch").click();
    await page.waitForFunction(
      () => document.querySelector(".film video").currentTime > 0,
    );
    const screen = page.locator(".film video");
    // WebKit on Windows may expose the initial presentation dimensions.
    const [w, h, d] = await screen.evaluate((v) => [
      v.videoWidth,
      v.videoHeight,
      Math.round(v.duration),
    ]);
    assert.equal(d, 48);
    assert.ok(Math.abs(w / h - 1920 / 804) < 0.02);
    if (name !== "webkit") assert.deepEqual([w, h], [1920, 804]);
    assert.ok(
      await page
        .locator(".reel")
        .last()
        .evaluate((v) => v.paused),
    );
    await page.locator(".run-film").click();
    assert.ok(await screen.evaluate((v) => v.paused));
    await page.locator(".volume").click();
    assert.ok(await screen.evaluate((v) => v.muted));
    await page.locator(".volume").click();
    assert.ok(!(await screen.evaluate((v) => v.muted)));
    if (name === "chromium") {
      await page.locator(".fullscreen").click();
      await page.waitForFunction(() =>
        document.fullscreenElement?.matches(".screen"),
      );
      await page.locator(".fullscreen").click();
      await page.waitForFunction(() => !document.fullscreenElement);
    }
    const seek = page.locator("#seek");
    await seek.evaluate((el) => {
      el.value = "36";
      el.dispatchEvent(new Event("input"));
    });
    await page.locator(".run-film").click();
    await page.waitForFunction(() => {
      const v = document.querySelector(".film video");
      return !v.seeking && v.currentTime > 36.1;
    });
    await page.keyboard.press("Escape");
    await page.locator(".film").waitFor({ state: "hidden" });
    await waitReel("orrery-tall");
    assert.ok(await screen.evaluate((v) => v.paused));
    for (const btn of await page.locator(".scene-tabs button").all()) {
      await btn.click();
      assert.equal(await page.locator(".exhibit article:visible").count(), 1);
      assert.equal(
        await page.locator(".exhibit article:visible").getAttribute("id"),
        await btn.getAttribute("aria-controls"),
      );
    }
    assert.deepEqual(errors, []);
  });
}
