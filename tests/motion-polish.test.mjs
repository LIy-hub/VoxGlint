import { test } from "node:test";
import assert from "node:assert/strict";
import { chromium } from "playwright";
import { server } from "../server.mjs";

if ((process.env.BROWSERS || "chromium").includes("chromium"))
  test("Motion remains optional, short, scroll-driven and content-safe", async (t) => {
    const s = server();
    await new Promise((resolve) => s.listen(0, "127.0.0.1", resolve));
    t.after(() => s.close());
    const base = "http://127.0.0.1:" + s.address().port + "/";
    const browser = await chromium.launch();
    t.after(() => browser.close());

    // Record calls to WAAPI without changing their behavior. This avoids
    // missing a short sequence simply because the test observed too late.
    const page = await browser.newPage({
      viewport: { width: 1366, height: 720 },
      reducedMotion: "no-preference",
    });
    await page.addInitScript(() => {
      window.__motionCalls = [];
      const animate = Element.prototype.animate;
      Element.prototype.animate = function (frames, options) {
        window.__motionCalls.push({
          section: this.classList.contains("chapter")
            ? "chapter"
            : this.className,
          duration: typeof options === "number" ? options : options.duration,
          frames,
        });
        return animate.call(this, frames, options);
      };
    });
    await page.goto(base + "technology.html");
    const isFullContent = () =>
      page.evaluate(() =>
        Array.from(document.querySelectorAll(".chapter")).every((node) => {
          const style = getComputedStyle(node);
          return (
            style.display !== "none" &&
            style.visibility === "visible" &&
            Number(style.opacity) > 0 &&
            node.getBoundingClientRect().height > 0
          );
        }),
      );
    assert.ok(await isFullContent(), "Content must not begin hidden");
    assert.equal(await page.evaluate(() => window.__motionCalls.length), 0);
    assert.equal(
      await page
        .locator(".header")
        .evaluate((node) => node.classList.contains("has-scrolled")),
      false,
    );

    const target = page.locator(".chapter").last();
    assert.ok(
      await target.evaluate(
        (el) => el.getBoundingClientRect().top > innerHeight,
      ),
    );
    await target.evaluate((el) =>
      el.scrollIntoView({ block: "center", behavior: "instant" }),
    );
    await page.waitForFunction(() =>
      document.querySelector(".header").classList.contains("has-scrolled"),
    );
    await page.waitForFunction(() =>
      window.__motionCalls.some((call) => call.section === "chapter"),
    );
    const calls = await page.evaluate(() => window.__motionCalls);
    for (const call of calls) {
      assert.ok(
        call.duration > 0 && call.duration <= 450,
        "Scroll motion stays brief",
      );
    }
    await page.waitForFunction(
      () =>
        !document.getAnimations().some((item) => item.playState === "running"),
    );
    assert.ok(await isFullContent());

    const count = await page.evaluate(() => window.__motionCalls.length);
    await page.evaluate(() => window.scrollTo({ top: 0, behavior: "instant" }));
    await page.waitForFunction(
      () =>
        !document.querySelector(".header").classList.contains("has-scrolled"),
    );
    // The same section is not animated repeatedly when re-entering viewport.
    await target.evaluate((el) =>
      el.scrollIntoView({ block: "center", behavior: "instant" }),
    );
    await page.waitForFunction(() =>
      document.querySelector(".header").classList.contains("has-scrolled"),
    );
    // Wait for the observer delivery, not for an arbitrary animation time.
    await target.evaluate(
      (el) =>
        new Promise((resolve) => {
          const observer = new IntersectionObserver(() => {
            observer.disconnect();
            resolve();
          });
          observer.observe(el);
        }),
    );
    assert.equal(await page.evaluate(() => window.__motionCalls.length), count);

    await page.emulateMedia({ reducedMotion: "reduce" });
    await page.goto(base + "zh/technology.html");
    assert.ok(await isFullContent());
    await page
      .locator(".chapter")
      .last()
      .evaluate((el) =>
        el.scrollIntoView({ block: "center", behavior: "instant" }),
      );
    await page.waitForFunction(() =>
      document.querySelector(".header").classList.contains("has-scrolled"),
    );
    await page
      .locator(".chapter")
      .last()
      .evaluate(
        (el) =>
          new Promise((resolve) => {
            const observer = new IntersectionObserver(() => {
              observer.disconnect();
              resolve();
            });
            observer.observe(el);
          }),
      );
    assert.equal(await page.evaluate(() => window.__motionCalls.length), 0);
    assert.ok(await isFullContent());
    assert.equal(
      await page.evaluate(() =>
        document.getAnimations().some((item) => item.playState === "running"),
      ),
      false,
    );

    // The page stays usable with scripts disabled, even though the motion
    // enhancement and JS-managed scroll state are unavailable.
    const staticPage = await browser.newPage({
      javaScriptEnabled: false,
      viewport: { width: 390, height: 840 },
    });
    await staticPage.goto(base + "technology.html");
    const chapters = staticPage.locator(".chapter");
    assert.ok((await chapters.count()) > 1);
    for (const chapter of await chapters.all()) {
      assert.ok(await chapter.isVisible());
      assert.ok(await chapter.locator("h2").isVisible());
    }
  });
