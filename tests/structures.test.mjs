import { test } from "node:test";
import assert from "node:assert/strict";
import { once } from "node:events";
import { readFile } from "node:fs/promises";
import { createHash } from "node:crypto";
import { chromium, firefox, webkit } from "playwright";
import sharp from "sharp";
import { server } from "../server.mjs";
import { reels } from "../src/reels.mjs";
import { structures } from "../src/structures.mjs";
import { photos, originals, widths } from "../src/photos.mjs";

test("Gallery artwork is unique, independent of the feature stills, and available at capture resolution", async () => {
  assert.ok(photos.length >= 10);
  const seen = new Set(),
    source = new Set();
  for (const [id, path] of originals) {
    assert.ok(!source.has(path), path);
    source.add(path);
    const size = widths(path).at(-1);
    if (photos.some(([key]) => key === id)) assert.equal(size, 2560);
    const file =
      "dist/assets/" +
      (path.startsWith("v033/") ? "" : "cinema/") +
      id +
      "-" +
      size +
      ".webp";
    const content = await readFile(file);
    const dims = await sharp(content).metadata();
    assert.equal(dims.width, size);
    assert.equal(dims.height, (size * 9) / 16);
    const hash = createHash("sha256").update(content).digest("hex");
    assert.ok(!seen.has(hash), id);
    seen.add(hash);
  }
});

test("Seven camera moves have separate responsive encodes with web playback headers", async () => {
  assert.deepEqual(
    reels.map(([id]) => id),
    ["wilds", "nether", "orrery"],
  );
  assert.deepEqual(
    structures.map(([id]) => id),
    ["monument", "trials", "ancient", "village"],
  );
  const seen = new Set();
  for (const [id] of [...reels, ...structures]) {
    const hero = reels.some(([key]) => key === id);
    for (const small of [false, true]) {
      const name = hero
        ? "cinema/" + id + (small ? "-tall" : "-wide")
        : "structures/" + id + (small ? "-mobile" : "");
      const bytes = await readFile("dist/assets/" + name + ".mp4");
      const hash = createHash("sha256").update(bytes).digest("hex");
      assert.ok(!seen.has(hash), name);
      seen.add(hash);
      assert.equal(bytes.toString("ascii", 4, 8), "ftyp");
      assert.ok(
        bytes.indexOf("moov") > 0 &&
          bytes.indexOf("moov") < bytes.indexOf("mdat"),
        name,
      );
      if (hero || !small) {
        const { width, height } = await sharp(
          "dist/assets/" + name + ".webp",
        ).metadata();
        assert.ok(
          Math.abs(width / height - (hero && small ? 9 / 16 : 16 / 9)) < 0.001,
        );
      }
    }
  }
});

for (const name of (process.env.BROWSERS || "chromium").split(",")) {
  test(
    name +
      " · architecture replay, responsive video, change of scene and reduced motion",
    async (t) => {
      const s = server();
      s.listen(0, "127.0.0.1");
      await once(s, "listening");
      t.after(() => s.close());
      const base = "http://127.0.0.1:" + s.address().port + "/";
      const b = await { chromium, firefox, webkit }[name].launch();
      t.after(() => b.close());
      const page = await b.newPage({
        viewport: { width: 390, height: 844 },
        hasTouch: true,
        reducedMotion: "reduce",
      });
      page.setDefaultTimeout(10000);
      const errors = [],
        requests = [];
      page.on("pageerror", (e) => errors.push(e.message));
      page.on("response", (r) => {
        if (r.status() >= 400) errors.push(r.url());
      });
      page.on("request", (r) => {
        if (new URL(r.url()).pathname.endsWith(".mp4")) requests.push(r.url());
      });
      const $ = (selector) => page.locator(selector);
      const scene = (i) => $("[data-building]").nth(i);
      const center = (selector) =>
        $(selector).evaluate((el) =>
          el.scrollIntoView({ block: "center", behavior: "instant" }),
        );
      const running = (src) =>
        page.waitForFunction((src) => {
          const v = document.querySelector(".landmark-media video");
          return (
            v &&
            !v.paused &&
            v.currentTime > 0 &&
            v.currentSrc.includes(src) &&
            v.classList.contains("ready")
          );
        }, src);
      const still = (id) =>
        page.waitForFunction((id) => {
          const images = document.querySelectorAll(".landmark-media img");
          return (
            images.length === 1 &&
            images[0].naturalWidth &&
            images[0].src.includes(id + ".webp")
          );
        }, id);
      await page.goto(base + "zh/");
      const early = await page.evaluate(() =>
        performance
          .getEntriesByType("resource")
          .map((e) => e.name)
          .filter((u) => u.includes("/structures/")),
      );
      assert.ok(early.some((u) => u.endsWith("monument-preview.webp")));
      assert.ok(!early.some((u) => u.endsWith("monument.webp")));
      await center(".vb-sequence");
      assert.equal(await $(".vb-sequence.in-view").count(), 0);
      await $(".vb-replay").click();
      await page.waitForFunction(() =>
        document
          .querySelector(".vb-sequence")
          .getAnimations({ subtree: true })
          .some(
            (a) =>
              a.animationName === "vb-develop" &&
              a.effect.getTiming().duration > 500,
          ),
      );
      await center("#structures");
      assert.deepEqual(
        await $("[data-building]").allTextContents(),
        structures.map((s) => s[2]),
      );
      await still("monument");
      await scene(1).tap();
      await still("trials");
      assert.equal(requests.length, 0);
      await $(".landmark-toggle").tap();
      await running("trials-mobile.mp4");
      await $(".landmark-toggle").tap();
      assert.ok(await $(".landmark-media video").evaluate((v) => v.paused));
      await page.emulateMedia({ reducedMotion: "no-preference" });
      await scene(2).tap();
      await scene(0).tap();
      await scene(3).tap();
      await still("village");
      assert.equal(await $(".landmark-media video").count(), 0);
      assert.equal(
        await $(".landmark-caption").textContent(),
        structures[3][4],
      );
      await $(".landmark-toggle").tap();
      await running("village-mobile.mp4");
      await $(".landmark-media video").evaluate(
        (v) => (v.currentTime = v.duration - 0.25),
      );
      await running("monument-mobile.mp4");
      assert.equal(await $(".landmark-media video").count(), 1);
      await center("#difference");
      await page.waitForFunction(
        () => document.querySelector(".landmark-media video")?.paused,
      );
      await page.setViewportSize({ width: 1400, height: 850 });
      await page.goto(base);
      await $(".playback").click();
      await center(".vb-sequence");
      await $(".vb-sequence.in-view").waitFor();
      await center("#structures");
      await running("monument.mp4");
      await scene(2).click();
      await running("ancient.mp4");
      assert.equal(
        await $(".landmark-caption").textContent(),
        structures[2][3],
      );
      await page.emulateMedia({ reducedMotion: "reduce" });
      await page.waitForFunction(
        () => document.querySelector(".landmark-media video")?.paused,
      );
      assert.deepEqual(errors, []);
    },
  );
}

if ((process.env.BROWSERS || "chromium").includes("chromium")) {
  test("A direct visit to the structures plays a full cut without fetching the hero", async (t) => {
    const service = server();
    service.listen(0, "127.0.0.1");
    await once(service, "listening");
    t.after(() => service.close());
    const browser = await chromium.launch();
    t.after(() => browser.close());
    const page = await browser.newPage({
      viewport: { width: 1366, height: 768 },
      reducedMotion: "no-preference",
    });
    page.setDefaultTimeout(15000);
    const movies = new Set(),
      errors = [];
    page.on("request", (r) => {
      const path = new URL(r.url()).pathname;
      if (path.endsWith(".mp4")) movies.add(path);
    });
    page.on("pageerror", (e) => errors.push(e.message));
    await page.goto(
      "http://127.0.0.1:" + service.address().port + "/zh/#structures",
    );
    // Observe the actual handoff. A seek to the end would only test the
    // unbuffered fallback and miss a regression to stills between the shots.
    await page.waitForFunction(() => {
      const [from, to] = document.querySelectorAll(".landmark-media video");
      if (!from || !to || from.paused || to.paused || !to.currentTime)
        return false;
      const opacity = Number(getComputedStyle(to).opacity);
      return (
        from.currentSrc.endsWith("/monument.mp4") &&
        to.currentSrc.endsWith("/trials.mp4") &&
        from.currentTime > 0 &&
        opacity > 0 &&
        opacity < 1
      );
    });
    await page.waitForFunction(() => {
      const clips = document.querySelectorAll(".landmark-media video");
      return (
        clips.length === 1 &&
        clips[0].currentSrc.endsWith("/trials.mp4") &&
        clips[0].muted &&
        clips[0].playsInline &&
        !clips[0].paused
      );
    });
    assert.equal(
      await page
        .locator('[data-building="trials"]')
        .getAttribute("aria-pressed"),
      "true",
    );
    assert.deepEqual(
      [...movies],
      ["/assets/structures/monument.mp4", "/assets/structures/trials.mp4"],
    );
    assert.deepEqual(errors, []);
  });

  test("Narrow screens · real touch, delayed poster, inline controls and image-only mode", async (t) => {
    const s = server();
    s.listen(0, "127.0.0.1");
    await once(s, "listening");
    t.after(() => s.close());
    const base = "http://127.0.0.1:" + s.address().port + "/";
    const b = await chromium.launch();
    t.after(() => b.close());
    const options = {
      viewport: { width: 390, height: 840 },
      hasTouch: true,
      isMobile: true,
      reducedMotion: "reduce",
    };
    const p = await b.newPage(options);
    const session = await p.context().newCDPSession(p);
    const movies = [];
    p.on("request", (r) => {
      if (new URL(r.url()).pathname.endsWith(".mp4")) movies.push(r.url());
    });
    let release;
    const wait = new Promise((resolve) => (release = resolve));
    await p.route("**/trials.webp", async (route) => {
      await wait;
      await route.continue();
    });
    await p.goto(base + "zh/#structures");
    await p.waitForFunction(
      () => document.querySelector(".landmark-media img")?.naturalWidth,
    );
    const frame = p.locator(".landmark-frame"),
      buttons = p.locator("[data-building]");
    const rect = await frame.boundingBox(),
      y = rect.y + rect.height * 0.55;
    const gesture = (type, dx) =>
      session.send("Input.dispatchTouchEvent", {
        type,
        touchPoints:
          dx === undefined ? [] : [{ x: rect.x + rect.width * 0.79 + dx, y }],
      });
    const swipe = async () => {
      await gesture("touchStart", 0);
      for (let dx = -20; dx >= -160; dx -= 20) await gesture("touchMove", dx);
      await gesture("touchEnd");
    };
    await swipe();
    assert.equal(await buttons.nth(1).getAttribute("aria-pressed"), "true");
    assert.ok(
      (await p.locator(".landmark-media img").getAttribute("src")).endsWith(
        "monument.webp",
      ),
    );
    await swipe();
    await p.waitForFunction(() =>
      document
        .querySelector(".landmark-media img")
        ?.src.endsWith("ancient.webp"),
    );
    const late = p.waitForResponse((r) =>
      new URL(r.url()).pathname.endsWith("trials.webp"),
    );
    release();
    await late;
    await p.evaluate(
      () =>
        new Promise((resolve) =>
          requestAnimationFrame(() => requestAnimationFrame(() => resolve())),
        ),
    );
    assert.ok(
      (await p.locator(".landmark-media img").getAttribute("src")).endsWith(
        "ancient.webp",
      ),
    );
    assert.equal(
      await p.locator(".landmark-caption").textContent(),
      structures[2][4],
    );
    assert.deepEqual(await frame.boundingBox(), rect);
    // A failed poster request may not clear the previous view or leave a
    // building selected while another one is still on screen.
    await p.route("**/village.webp", (route) => route.abort(), { times: 1 });
    await buttons.nth(3).tap();
    await p.waitForFunction(() =>
      document
        .querySelector(".landmark-caption")
        .textContent.includes("加载失败"),
    );
    assert.equal(await buttons.nth(2).getAttribute("aria-pressed"), "true");
    assert.ok(
      (await p.locator(".landmark-media img").getAttribute("src")).endsWith(
        "ancient.webp",
      ),
    );
    await buttons.nth(3).tap();
    await p.waitForFunction(() =>
      document
        .querySelector(".landmark-media img")
        ?.src.endsWith("village.webp"),
    );
    assert.equal(
      await p.locator(".landmark-caption").textContent(),
      structures[3][4],
    );
    assert.equal(movies.length, 0);
    for (const [w, h] of [
      [320, 570],
      [360, 760],
      [390, 840],
      [421, 733],
      [430, 930],
      [568, 320],
      [740, 360],
      [844, 390],
    ]) {
      await p.setViewportSize({ width: w, height: h });
      for (const lang of ["", "zh/"]) {
        await p.goto(base + lang + "#structures");
        await p.evaluate(() => document.fonts.ready);
        const errors = await p.evaluate(() => {
          const issues = [];
          if (document.documentElement.scrollWidth > innerWidth)
            issues.push("overflow");
          const controls = Array.from(
            document.querySelectorAll("[data-building],.landmark-toggle"),
          );
          const boxes = controls.map((el) => el.getBoundingClientRect());
          if (
            innerWidth >= 550 &&
            innerHeight <= 530 &&
            innerWidth > innerHeight
          ) {
            const stage = document
              .querySelector(".landmark-frame")
              .getBoundingClientRect();
            const list = document
              .querySelector(".landmark-list")
              .getBoundingClientRect();
            if (
              stage.right > list.left + 1 ||
              stage.bottom > innerHeight + 1 ||
              list.bottom > innerHeight + 1
            )
              issues.push("landscape controls outside screen");
          }
          for (const [i, button] of controls.entries()) {
            const a = boxes[i];
            if (
              a.width < 44 ||
              a.height < 44 ||
              a.left < 0 ||
              a.right > innerWidth ||
              button.scrollWidth > button.clientWidth + 1
            )
              issues.push(button.textContent + " size");
            if (
              boxes
                .slice(i + 1)
                .some(
                  (b) =>
                    Math.min(a.right, b.right) > Math.max(a.left, b.left) + 1 &&
                    Math.min(a.bottom, b.bottom) > Math.max(a.top, b.top) + 1,
                )
            )
              issues.push(button.textContent + " overlap");
          }
          return issues;
        });
        assert.deepEqual(errors, [], lang + w + JSON.stringify(errors));
      }
    }
    assert.equal(movies.length, 0);
    const simple = await b.newPage({ ...options, javaScriptEnabled: false });
    await simple.goto(base + "zh/#structures");
    assert.equal(
      await simple.locator("#structures noscript a:visible").count(),
      4,
    );
    assert.equal(await simple.locator("#structures button:visible").count(), 0);
    const cover = simple.locator(".landmark-media noscript img");
    await cover.evaluate((img) => img.decode());
    assert.deepEqual(
      await cover.boundingBox(),
      await simple.locator(".landmark-frame").boundingBox(),
    );
  });
}
