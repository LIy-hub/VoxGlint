import { test } from "node:test";
import assert from "node:assert/strict";
import { chromium, firefox, webkit } from "playwright";
import { AxeBuilder } from "@axe-core/playwright";
import { server } from "../server.mjs";

const choice = 'input[name="appearance"]';
const scheme = (page) =>
  page.evaluate(() => getComputedStyle(document.documentElement).colorScheme);
const key = "voxglint.theme";
for (const name of (process.env.BROWSERS || "chromium").split(",")) {
  test(
    name +
      " site appearance follows the OS, persists explicit choices and handles blocked storage",
    async (t) => {
      const service = server();
      await new Promise((r) => service.listen(0, "127.0.0.1", r));
      t.after(() => service.close());
      const base = "http://127.0.0.1:" + service.address().port + "/";
      const engine = await { chromium, firefox, webkit }[name].launch();
      t.after(() => engine.close());
      const opts = {
        viewport: { width: 390, height: 844 },
        hasTouch: true,
        colorScheme: "dark",
        reducedMotion: "reduce",
        ...(name === "firefox" ? {} : { isMobile: true }),
      };
      const ctx = await engine.newContext(opts);
      ctx.setDefaultTimeout(6000);
      const p = await ctx.newPage();
      const errors = [];
      p.on("pageerror", (err) => errors.push(err.message));
      p.on("console", (m) => {
        if (m.type() === "error") errors.push(m.text());
      });
      const $ = (s) => p.locator(s);
      const choose = async (page, mode) => {
        await page.locator("#theme-toggle").tap();
        await page.locator(choice + '[value="' + mode + '"]').tap();
        await page.locator("#theme-options").waitFor({ state: "hidden" });
        assert.equal(
          await page.locator(choice + ":checked").inputValue(),
          mode,
        );
      };
      await p.goto(base + "zh/download.html#macos");
      assert.equal(await scheme(p), "dark");
      assert.equal(await $(choice + ":checked").inputValue(), "system");
      assert.equal(
        await p.evaluate((key) => localStorage.getItem(key), key),
        null,
      );
      await p.emulateMedia({ colorScheme: "light" });
      assert.equal(await scheme(p), "light");
      await choose(p, "dark");
      await p.emulateMedia({ colorScheme: "dark" });
      await p.emulateMedia({ colorScheme: "light" });
      assert.equal(await scheme(p), "dark");
      assert.equal(
        await p.evaluate((key) => localStorage.getItem(key), key),
        "dark",
      );
      const other = await ctx.newPage();
      await other.emulateMedia({ colorScheme: "light" });
      await other.goto(base + "docs.html#macos");
      assert.equal(await scheme(other), "dark");
      await $("#menu-toggle").tap();
      await $(".language").tap();
      await p.waitForURL(base + "download.html#macos");
      assert.equal(await scheme(p), "dark");
      await $("#theme-toggle").press("Enter");
      assert.ok(await $(choice + '[value="dark"]:focus').count());
      await p.keyboard.press("ArrowUp");
      assert.equal(await scheme(p), "light");
      await p.keyboard.press("Escape");
      assert.ok(await $("#theme-toggle:focus").count());
      assert.ok(await $("#theme-options").isHidden());
      await other.waitForFunction(
        () => document.documentElement.dataset.theme === "light",
      );
      await choose(p, "system");
      await other.waitForFunction(
        () => !document.documentElement.hasAttribute("data-theme"),
      );
      assert.equal(
        await p.evaluate((key) => localStorage.getItem(key), key),
        null,
      );
      await p.emulateMedia({ colorScheme: "dark" });
      assert.equal(await scheme(p), "dark");
      assert.equal(await scheme(other), "light");
      await other.close();

      // Tap by screen position. A locator may scroll the sticky header into
      // view before the event, masking a focus-induced jump in WebKit.
      await p.emulateMedia({ reducedMotion: "no-preference" });
      const tapHere = async (sel) => {
        const box = await $(sel).boundingBox();
        await p.touchscreen.tap(box.x + box.width / 2, box.y + box.height / 2);
      };
      await p.evaluate(() => scrollTo({ top: 365, behavior: "instant" }));
      await p.waitForFunction(() =>
        document.querySelector(".header.has-scrolled"),
      );
      for (const mode of ["light", "system"]) {
        await tapHere("#theme-toggle");
        await $("#theme-options").waitFor();
        await tapHere(choice + '[value="' + mode + '"]');
        await $("#theme-options").waitFor({ state: "hidden" });
        // Allow native focus scrolling and the theme transition to settle.
        await p.waitForTimeout(360);
        assert.equal(await p.evaluate(() => scrollY), 365);
        assert.equal(await $(choice + ":checked").inputValue(), mode);
      }
      await p.emulateMedia({ reducedMotion: "reduce" });
      await p.evaluate(() => scrollTo({ top: 0, behavior: "instant" }));
      await $("#menu-toggle").tap();
      await $("#theme-toggle").tap();
      assert.ok(await $("#nav-links").isHidden());
      assert.ok(await $("#theme-options").isVisible());
      await $("#menu-toggle").tap();
      assert.ok(await $("#nav-links").isVisible());
      assert.ok(await $("#theme-options").isHidden());
      await $("#menu-toggle").tap();
      for (const width of [
        320, 361, 568, 760, 761, 900, 901, 1024, 1100, 1101, 1440,
      ]) {
        await p.setViewportSize({ width, height: width === 568 ? 320 : 766 });
        await $("#theme-toggle").tap();
        const fits = await p.evaluate(() => {
          const options = document
            .getElementById("theme-options")
            .getBoundingClientRect();
          const items = [
            ...document.querySelectorAll(
              ".header .brand, .header nav a, #menu-toggle, #theme-toggle",
            ),
          ]
            .map((el) => el.getBoundingClientRect())
            .filter((r) => r.width > 0)
            .sort((a, b) => a.left - b.left);
          return (
            document.documentElement.scrollWidth <= innerWidth + 1 &&
            options.left >= 0 &&
            options.right <= innerWidth + 1 &&
            options.bottom <= innerHeight &&
            items.every(
              (r, i) =>
                r.left >= 0 &&
                r.right <= innerWidth + 1 &&
                (!i || items[i - 1].right <= r.left + 1),
            )
          );
        });
        assert.ok(fits, "header collision at " + width);
        await p.keyboard.press("Escape");
      }
      if (name === "chromium") {
        const issues = [];
        for (const [page, width] of [
          ["zh/download.html#macos", 390],
          ["docs.html#macos", 1366],
          ["zh/", 390],
          ["technology.html", 1024],
          ["gallery.html", 768],
          ["download.html", 1320],
        ]) {
          await p.setViewportSize({ width, height: 844 });
          await p.goto(base + page);
          if (page.startsWith("zh/download")) {
            await $("#mac-hash summary").click();
            await $("#theme-toggle").click();
          }
          const { violations } = await new AxeBuilder({ page: p })
            .withTags(["wcag2a", "wcag2aa", "wcag21a", "wcag21aa"])
            .analyze();
          for (const v of violations)
            issues.push([
              page,
              v.id,
              v.nodes.slice(0, 3).map((n) => [n.target, n.failureSummary]),
            ]);
        }
        assert.deepEqual(issues, []);
      }
      assert.deepEqual(errors, []);
      // The saved preference should apply even before the deferred scripts arrive.
      const early = await engine.newPage({ ...opts, colorScheme: "light" });
      await early.addInitScript(
        (key) => localStorage.setItem(key, "dark"),
        key,
      );
      let resume;
      const gate = new Promise((resolve) => (resume = resolve));
      await early.route(/interactions\.js\?/, async (route) => {
        await gate;
        await route.continue();
      });
      try {
        await early.goto(base + "zh/download.html", { waitUntil: "commit" });
        await early.waitForSelector(".platforms", { timeout: 6000 });
        assert.ok(await early.locator("html.no-js").count());
        assert.equal(await scheme(early), "dark");
        assert.equal(
          await early.locator("#night-chrome").getAttribute("media"),
          "all",
        );
      } finally {
        resume();
      }
      await early.waitForLoadState();
      await early.close();
      const plain = await engine.newPage({ ...opts, javaScriptEnabled: false });
      await plain.goto(base + "zh/download.html#macos");
      assert.equal(await scheme(plain), "dark");
      assert.ok(await plain.locator("#theme-toggle").isHidden());
      assert.ok(await plain.locator("#mac-download").isVisible());
      await plain.close();
      const blocked = await engine.newPage(opts);
      blocked.setDefaultTimeout(5000);
      await blocked.addInitScript(() =>
        Object.defineProperty(window, "localStorage", {
          get() {
            throw new DOMException("Blocked", "SecurityError");
          },
        }),
      );
      await blocked.goto(base + "zh/docs.html");
      assert.equal(await scheme(blocked), "dark");
      await choose(blocked, "light");
      assert.equal(await scheme(blocked), "light");
      await blocked.locator("#menu-toggle").tap();
      assert.ok(await blocked.locator(".language").isVisible());
      await blocked.close();
    },
  );
}
