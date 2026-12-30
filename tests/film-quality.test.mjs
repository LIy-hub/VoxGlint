import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { readFile } from "node:fs/promises";
import { once } from "node:events";
import { chromium, webkit } from "playwright";
import { server } from "../server.mjs";

test("both home pages use the current film bytes and both tracks keep music credits", async () => {
  const home = await Promise.all(
    ["dist/index.html", "dist/zh/index.html"].map((f) => readFile(f, "utf8")),
  );
  const digests = new Set();
  for (const file of ["voxglint-film.mp4", "voxglint-film-mobile.mp4"]) {
    const bytes = await readFile("dist/assets/cinema/" + file);
    const digest = createHash("sha256")
      .update(bytes)
      .digest("hex")
      .slice(0, 12);
    digests.add(digest);
    for (const html of home)
      assert.ok(html.includes("/assets/cinema/" + file + "?v=" + digest + '"'));
    // Fast start keeps the metadata ahead of the media stream.
    const moov = bytes.indexOf("moov"),
      mdat = bytes.indexOf("mdat");
    assert.ok(moov > 0 && moov < mdat);
    const metadata = bytes.subarray(moov, mdat);
    for (const name of [
      "LiisMoor",
      "Emerge (Afterlight Mix)",
      "C418",
      "Aria Math",
      "Moog City",
      "stranger_think",
      "Salamander Grand Piano",
      "Alexander Holm",
      "CC BY 3.0",
    ])
      assert.ok(metadata.includes(name), file + " is missing " + name);
  }
  assert.equal(digests.size, 2);
});

for (const engine of [chromium, webkit]) {
  if (!(process.env.BROWSERS || "chromium").split(",").includes(engine.name()))
    continue;
  test(
    engine.name() +
      " mobile film switches tracks at the same time and respects pause",
    async (t) => {
      const service = server();
      service.listen(0, "127.0.0.1");
      await once(service, "listening");
      t.after(() => service.close());
      const browser = await engine.launch();
      t.after(() => browser.close());
      const p = await browser.newPage({
        isMobile: true,
        hasTouch: true,
        viewport: { width: 320, height: 700 },
        reducedMotion: "reduce",
      });
      // WebKit may report its presentation size instead of the encoded size.
      // Record requests at the server, including native video backend reads.
      const movies = [],
        errors = [];
      service.on("request", (r) => {
        if (r.url.includes("voxglint-film")) movies.push(r.url);
      });
      p.on("pageerror", (e) => errors.push(e.message));
      p.setDefaultTimeout(14000);
      const home = "http://127.0.0.1:" + service.address().port + "/";
      const player = p.locator(".film video");
      const quality = p.locator(".film-quality");
      await p.goto(home + "zh/");
      assert.equal(movies.length, 0);
      await p.locator(".watch").tap();
      const playing = (width, time) =>
        p.waitForFunction(
          ([width, time, webkit]) => {
            const v = document.querySelector(".film video");
            return (
              (webkit ? v.videoWidth > 0 : v.videoWidth === width) &&
              v.currentSrc.includes(
                width === 1280 ? "-mobile.mp4" : "-film.mp4",
              ) &&
              !v.seeking &&
              v.currentTime > time &&
              !v.paused
            );
          },
          [width, time, engine === webkit],
        );
      await playing(1280, 0);
      assert.match(movies[0], /voxglint-film-mobile\.mp4\?v=[0-9a-f]{12}$/);
      assert.ok(!movies.some((url) => url.includes("voxglint-film.mp4")));
      await p.locator(".run-film").tap();
      await p.locator(".volume").tap();
      await player.evaluate((v) => {
        v.currentTime = 22.25;
      });
      await p.waitForFunction(
        () => !document.querySelector(".film video").seeking,
      );
      await quality.tap();
      assert.equal(await quality.textContent(), "原画");
      assert.equal(
        await player.evaluate(
          (v) => v.paused && v.muted && Math.abs(v.currentTime - 22.25) < 0.1,
        ),
        true,
      );
      assert.ok(!movies.some((url) => url.includes("voxglint-film.mp4")));
      await p.locator(".run-film").tap();
      await playing(1920, 22.3);
      assert.ok(
        movies.some((url) => /voxglint-film\.mp4\?v=[0-9a-f]{12}$/.test(url)),
      );
      await quality.tap();
      await playing(1280, 22.4);
      assert.equal(await player.evaluate((v) => v.muted), true);
      assert.equal(await p.locator(".film-loading").isVisible(), false);
      assert.equal(await p.locator(".film-error").isVisible(), false);
      await p.locator(".film > .round").tap();
      await p.goto(home);
      await p.locator(".watch").tap();
      await playing(1280, 0);
      await p.locator(".run-film").tap();
      await quality.tap();
      assert.equal(await quality.textContent(), "Full HD");
      assert.equal(
        await p
          .locator(".screen-tools")
          .evaluate((e) => e.scrollWidth - e.clientWidth),
        0,
      );
      const rail = await p.locator("#seek").boundingBox();
      const view = await player.boundingBox();
      assert.ok(rail.width >= 260 && rail.y >= view.y + view.height - 1);
      await p.setViewportSize({ width: 667, height: 284 });
      await p.waitForFunction(
        () => matchMedia("(orientation: landscape)").matches,
      );
      const close = await p.locator(".film > .round").boundingBox();
      const frame = await player.boundingBox();
      assert.ok(close.y >= 0 && close.y + close.height <= frame.y + 1);
      const overlay = await p.locator("#seek").boundingBox();
      assert.ok(
        overlay.y >= frame.y &&
          overlay.y + overlay.height <= frame.y + frame.height + 1,
      );
      assert.deepEqual(errors, []);
    },
  );
}
