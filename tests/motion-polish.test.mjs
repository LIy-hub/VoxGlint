import { test } from "node:test";
import assert from "node:assert/strict";
import { chromium, webkit } from "playwright";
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

for (const engine of ["chromium", "webkit"]) {
  if (!(process.env.BROWSERS || "chromium").split(",").includes(engine))
    continue;
  test(
    engine + " reveals once, keeps scenes during loading and tracks the guide",
    async (t) => {
      const service = server();
      await new Promise((resolve) => service.listen(0, "127.0.0.1", resolve));
      t.after(() => service.close());
      const base = "http://127.0.0.1:" + service.address().port + "/zh/";
      const browser = await (
        engine === "chromium" ? chromium : webkit
      ).launch();
      t.after(() => browser.close());
      const p = await browser.newPage({
        isMobile: true,
        hasTouch: true,
        viewport: { width: 390, height: 844 },
        reducedMotion: "no-preference",
      });
      p.setDefaultTimeout(9000);
      const errors = [];
      p.on("pageerror", (e) => errors.push(e.message));
      await p.addInitScript(() => {
        const native = Element.prototype.animate;
        window.entrances = [];
        Element.prototype.animate = function (frames, options) {
          if (this.matches(".section-head > div, .compare")) {
            window.entrances.push({
              photo: this.matches(".compare"),
              frames,
              options,
            });
          }
          return native.call(this, frames, options);
        };
      });
      let release;
      const held = new Promise((resolve) => {
        release = resolve;
      });
      t.after(() => release());
      await p.route("**/cove-*.webp", async (route) => {
        await held;
        await route.continue();
      });
      await p.goto(base);
      await p.locator(".playback").evaluate((btn) => {
        if (!btn.classList.contains("stopped")) btn.click();
      });
      const scroll = async (sel, fraction) =>
        p.locator(sel).evaluate((node, f) => {
          scrollTo({
            top: scrollY + node.getBoundingClientRect().top - innerHeight * f,
            behavior: "instant",
          });
        }, fraction);
      assert.deepEqual(await p.evaluate(() => window.entrances), []);
      await scroll(".section-head", 0.84);
      await p.waitForFunction(() => window.entrances.some((e) => !e.photo));
      const opening = await p.evaluate(() =>
        window.entrances.find((e) => !e.photo),
      );
      assert.ok(
        opening.frames[0].opacity > 0 && opening.frames[0].opacity < 0.5,
      );
      assert.equal(opening.frames.at(-1).opacity, 1);
      assert.ok(opening.options.duration <= 650);
      assert.equal(
        await p
          .locator(".transport")
          .evaluate((e) => getComputedStyle(e).opacity),
        "1",
      );
      if (
        engine === "chromium" &&
        (await p.evaluate(() =>
          CSS.supports("animation-timeline: scroll(root)"),
        ))
      ) {
        await p.waitForFunction(
          () =>
            new DOMMatrix(
              getComputedStyle(document.querySelector(".poster")).transform,
            ).m42 > 5,
        );
      }
      await scroll(".compare", 0.79);
      await p.waitForFunction(() => window.entrances.some((e) => e.photo));
      await p.emulateMedia({ reducedMotion: "reduce" });
      await p.waitForFunction(
        () => !document.getAnimations().some((a) => a.playState === "running"),
      );
      await p.emulateMedia({ reducedMotion: "no-preference" });
      await scroll(".hero", 0);
      await p.waitForFunction(() => window.scrollY === 0);
      await scroll(".exhibit", 0.1);
      await p.locator("#view-beneath img").evaluate((el) => el.decode());
      const tabs = p.locator(".scene-tabs button");
      await tabs.nth(1).tap();
      assert.match(
        await p.locator(".exhibit").evaluate((e) => e.style.backgroundImage),
        /beneath-/,
      );
      await tabs.nth(2).tap();
      release();
      await p.locator("#view-sand img").evaluate((el) => el.decode());
      await p.waitForFunction(
        () => document.querySelector(".exhibit").style.backgroundImage === "",
      );
      assert.equal(
        await p.locator(".exhibit article:visible").getAttribute("id"),
        "view-sand",
      );
      await scroll(".section-head", 0.2);
      await p.waitForFunction(
        () =>
          document.querySelector(".section-head").getBoundingClientRect().top <
          innerHeight / 2,
      );
      assert.equal(await p.evaluate(() => window.entrances.length), 2);
      await p.goto(base + "docs.html");
      for (const id of ["settings", "verify", "install"]) {
        await scroll("#" + id, 0.18);
        await p.waitForFunction(
          (hash) =>
            document.querySelector('.manual nav a[aria-current="location"]')
              ?.hash === hash,
          "#" + id,
        );
        assert.equal(await p.locator(".manual nav [aria-current]").count(), 1);
      }
      assert.deepEqual(errors, []);
    },
  );
}
