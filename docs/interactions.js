(() => {
  "use strict";

  document.documentElement.classList.remove("no-js");
  const zh = document.documentElement.lang === "zh-CN";
  const init = () => {
    // Deep links should open at their destination. Only animate in-page
    // navigation after the reader chooses a link, avoiding a fly-by of
    // everything above it (and unnecessary video requests along the way).
    document.addEventListener(
      "click",
      (event) => {
        if (event.target.closest('a[href^="#"]'))
          document.documentElement.classList.add("smooth-links");
      },
      { capture: true },
    );
    const legacy = {
      "#download": "download.html",
      "#install-guide": "docs.html#install",
      "#technology": "technology.html",
    };
    if (
      document.querySelector(".hero") &&
      Object.prototype.hasOwnProperty.call(legacy, location.hash)
    )
      location.replace(legacy[location.hash]);
    const language = document.querySelector(".language");
    const platforms = document.querySelectorAll(".platforms a");
    const guideLinks = document.querySelectorAll(
      '.header a[href="docs.html"], .footer a[href="docs.html"]',
    );
    const downloadLink = document.querySelector(".header .compact");
    const guidePage = document.querySelector(".manual");
    const syncLinks = () => {
      if (language) language.hash = location.hash;
      const mac =
        location.hash === "#macos" ||
        (!platforms.length && location.hash === "#mac-verify");
      if (platforms.length) {
        const selected = mac ? "#macos" : "#windows";
        for (const link of platforms) {
          if (link.hash === selected)
            link.setAttribute("aria-current", "location");
          else link.removeAttribute("aria-current");
        }
        document.querySelector(".skip").setAttribute("href", selected);
        for (const link of guideLinks)
          link.setAttribute(
            "href",
            mac ? "docs.html#macos" : "docs.html#install",
          );
      }
      if (downloadLink && (platforms.length || guidePage))
        downloadLink.setAttribute(
          "href",
          mac ? "download.html#macos" : "download.html",
        );
    };
    syncLinks();
    addEventListener("hashchange", syncLinks);

    // System mode has no stored override. The browser can react to OS changes
    // with CSS alone, and tabs use the same preference after a page restore.
    const appearance = document.querySelector(".appearance");
    const themeToggle = document.getElementById("theme-toggle");
    const options = document.getElementById("theme-options");
    const nightChrome = document.getElementById("night-chrome");
    if (appearance && themeToggle && options && nightChrome) {
      const themeKey = "voxglint.theme";
      const root = document.documentElement;
      const setTheme = (value) => {
        const theme = value === "light" || value === "dark" ? value : "system";
        if (theme === "system") {
          delete root.dataset.theme;
          nightChrome.media = "(prefers-color-scheme: dark)";
        } else {
          root.dataset.theme = theme;
          nightChrome.media = theme === "dark" ? "all" : "not all";
        }
        const radio = options.querySelector('input[value="' + theme + '"]');
        radio.checked = true;
        const title =
          options.querySelector("legend").textContent +
          " · " +
          radio.nextElementSibling.textContent;
        themeToggle.title = title;
        themeToggle.setAttribute("aria-label", title);
      };
      const closeTheme = (restoreFocus = false) => {
        if (options.hidden) return;
        options.hidden = true;
        themeToggle.setAttribute("aria-expanded", "false");
        if (restoreFocus) themeToggle.focus({ preventScroll: true });
      };
      const restorePreference = () => {
        let value;
        try {
          value = localStorage.getItem(themeKey);
        } catch {
          value = root.dataset.theme;
        }
        setTheme(value);
      };
      restorePreference();
      themeToggle.addEventListener("click", (event) => {
        // Moving focus to a radio and back during two quick taps makes mobile
        // WebKit scroll the document. Only move focus on keyboard activation.
        const keyboard = event.detail === 0;
        if (!options.hidden) return closeTheme(keyboard);
        options.hidden = false;
        themeToggle.setAttribute("aria-expanded", "true");
        if (keyboard)
          options.querySelector(":checked").focus({ preventScroll: true });
      });
      options.addEventListener("change", ({ target }) => {
        setTheme(target.value);
        try {
          if (target.value === "system") localStorage.removeItem(themeKey);
          else localStorage.setItem(themeKey, target.value);
        } catch {
          // Browsers may deny storage. The selection still applies to this page.
        }
      });
      options.addEventListener("click", (event) => {
        if (event.target.matches("input") && event.detail > 0) closeTheme();
      });
      appearance.addEventListener("keydown", (event) => {
        if (
          !options.hidden &&
          (event.key === "Escape" ||
            (event.target.matches("input") &&
              ["Enter", " "].includes(event.key)))
        ) {
          event.preventDefault();
          closeTheme(true);
        }
      });
      const dismissTheme = (event) => {
        if (!options.hidden && !appearance.contains(event.target)) closeTheme();
      };
      document.addEventListener("focusin", dismissTheme);
      document.addEventListener("pointerdown", dismissTheme);
      addEventListener("storage", (event) => {
        if (event.key === themeKey || event.key === null)
          setTheme(event.newValue);
      });
      addEventListener("pageshow", (event) => {
        if (!event.persisted) return;
        closeTheme();
        restorePreference();
      });
    }
    const motionPreference = matchMedia("(prefers-reduced-motion: reduce)");
    const bridge = document.querySelector(".vb-sequence");
    if (bridge) {
      const replay = document.querySelector(".vb-replay");
      replay.hidden = false;
      const playDiagram = () => {
        bridge.classList.remove("in-view");
        void bridge.offsetWidth;
        bridge.classList.add("in-view");
      };
      replay.addEventListener("click", playDiagram);
      motionPreference.addEventListener?.("change", () => {
        if (motionPreference.matches) bridge.classList.remove("in-view");
      });
      if (typeof IntersectionObserver === "function") {
        const observer = new IntersectionObserver(
          ([entry]) => {
            if (!entry.isIntersecting) bridge.classList.remove("in-view");
            else if (
              entry.intersectionRatio >= 0.24 &&
              !motionPreference.matches &&
              !document.hidden
            )
              bridge.classList.add("in-view");
          },
          { threshold: [0, 0.24] },
        );
        observer.observe(bridge);
      }
    }
    // Cancel in-flight section animations when the preference changes.
    const activeMotion = new Map();
    const motion = (target, frames, duration = 260, delay = 0) => {
      if (
        !target ||
        motionPreference.matches ||
        typeof target.animate !== "function"
      )
        return;
      activeMotion.get(target)?.cancel();
      const animation = target.animate(frames, {
        duration,
        delay,
        easing: "cubic-bezier(.22,.72,.22,1)",
        fill: "backwards",
      });
      activeMotion.set(target, animation);
      animation.finished
        .catch(() => {})
        .finally(() => {
          if (activeMotion.get(target) === animation)
            activeMotion.delete(target);
        });
    };
    const onMediaChange = (query, handle) => {
      if (query.addEventListener) query.addEventListener("change", handle);
      else query.addListener(handle);
    };
    onMediaChange(motionPreference, () => {
      if (motionPreference.matches)
        activeMotion.forEach((animation) => animation.cancel());
    });

    const header = document.querySelector(".header");
    const contents = [...document.querySelectorAll('.manual nav a[href^="#"]')]
      .map((link) => ({
        link,
        section: document.getElementById(link.hash.slice(1)),
      }))
      .filter((item) => item.section);
    let currentSection;
    function markSection() {
      if (!contents.length) return;
      // Change the navigation only when crossing a section heading.
      const line = Math.max(125, innerHeight * 0.3);
      let next = contents[0].link;
      for (const { link, section } of contents) {
        if (section.getBoundingClientRect().top > line) break;
        next = link;
      }
      if (next === currentSection) return;
      currentSection?.removeAttribute("aria-current");
      next.setAttribute("aria-current", "location");
      currentSection = next;
    }
    let scrollFrame = 0;
    const initialY = scrollY;
    let hasScrolled = false;
    const updateScroll = () => {
      scrollFrame = 0;
      markSection();
      header?.classList.toggle("has-scrolled", scrollY > 16);
    };
    function scheduleUpdate() {
      if (!scrollFrame) scrollFrame = requestAnimationFrame(updateScroll);
    }
    updateScroll();
    addEventListener(
      "scroll",
      () => {
        if (Math.abs(scrollY - initialY) > 2) hasScrolled = true;
        scheduleUpdate();
      },
      { passive: true },
    );
    if (contents.length) {
      addEventListener("resize", scheduleUpdate);
      document.addEventListener("toggle", scheduleUpdate, true);
    }

    // Default styles always show the finished page. Only animate new arrivals,
    // never the initial viewport, a deep link, or something being operated.
    if (typeof IntersectionObserver === "function") {
      const wideScreen = matchMedia("(min-width:761px)");
      const observer = new IntersectionObserver((entries) => {
        let lastTop = -Infinity,
          order = 0;
        for (const entry of entries) {
          if (!entry.isIntersecting) continue;
          const el = entry.target;
          observer.unobserve(el);
          if (
            !hasScrolled ||
            motionPreference.matches ||
            el.closest(":target") ||
            el.matches(":focus-within") ||
            el.hidden ||
            activeMotion.has(el)
          )
            continue;
          const top = entry.boundingClientRect.top;
          if (top < 0 || document.hidden) continue;
          // In a quick flick or Page Down jump, keep what is already at eye level legible.
          const arrived = top < innerHeight * 0.55;
          const desktop = wideScreen.matches;
          order = Math.abs(lastTop - top) < 65 ? Math.min(order + 1, 2) : 0;
          lastTop = top;
          const delay = arrived ? 0 : order * 60;
          const rise = arrived ? 8 : desktop ? 26 : 18;
          const duration = arrived ? 320 : desktop ? 580 : 500;
          // The buttons below a playing scene must stay at a fixed hit
          // position. Moving the box also makes scroll anchoring follow it.
          if (el.matches(".landmark-frame")) {
            motion(
              el,
              [{ opacity: arrived ? 0.86 : 0.5 }, { opacity: 1 }],
              duration,
            );
            continue;
          }
          if (el.matches(".exhibit, .cta")) {
            const image = el.querySelector(
              "article:not([hidden]) img, :scope > img",
            );
            if (image && !arrived)
              motion(
                image,
                [
                  { transform: "scale(1.055)", opacity: 0.68 },
                  { transform: "scale(1)", opacity: 1 },
                ],
                900,
              );
            continue;
          }
          const photo = el.matches(".gallery-card, .compare, .download-image");
          const chapter = el.matches(".chapter");
          motion(
            el,
            [
              {
                opacity: arrived ? 0.76 : photo ? 0.36 : 0.24,
                transform:
                  "translateY(" +
                  rise +
                  "px)" +
                  (photo && !arrived && el.id !== "compare"
                    ? " scale(.985)"
                    : ""),
              },
              { opacity: 1, offset: photo ? 0.88 : 0.68 },
              { opacity: 1, transform: "translateY(0)" },
            ],
            chapter ? Math.min(duration, 450) : duration,
            delay,
          );
        }
      });
      const parts = [
        ".section-head > *",
        ".compare",
        ".visual-note",
        ".exhibit",
        ".exhibit article:not([hidden]) .exhibit-copy",
        ".scene-tabs",
        ".engine > :is(p,h2,a)",
        ".landmark-frame",
        ".cta",
        ".cta > div",
        ".gallery-card",
        ".chapter",
        ".manual section > h2",
        ".install-steps li",
        ".download-image",
        ".download aside",
        ".quick > div",
      ];
      for (const el of document.querySelectorAll(parts.join(","))) {
        const rect = el.getBoundingClientRect();
        if (rect.top >= innerHeight && rect.height) observer.observe(el);
      }
      // A selection is an intentional change, not another scroll entrance.
      document
        .querySelector(".gallery-controls")
        ?.addEventListener("click", () => {
          document
            .querySelectorAll(".gallery-card")
            .forEach((el) => observer.unobserve(el));
        });
      function settleTarget(event) {
        for (const [node, animation] of activeMotion) {
          if (node.contains(event.target)) animation.cancel();
        }
      }
      document.addEventListener("focusin", settleTarget);
      document.addEventListener("pointerdown", settleTarget, { passive: true });
    }

    // A single glint on deliberate activation. No polling or idle animation.
    const activate = (event) => {
      const target = event.target.closest(
        ".button,.mobile-menu,.dialog-controls button,[data-gallery-filter]",
      );
      if (
        !target ||
        target.disabled ||
        matchMedia("(prefers-reduced-motion: reduce)").matches
      )
        return;
      if (
        event.type === "keydown" &&
        (!["Enter", " "].includes(event.key) || event.repeat)
      )
        return;
      if (event.type === "pointerdown" && event.button !== 0) return;
      target.classList.add("glint");
    };
    document.addEventListener("pointerdown", activate);
    document.addEventListener("keydown", activate);
    const settle = (event) => {
      if (event.animationName === "glint")
        event.target.classList.remove("glint");
    };
    document.addEventListener("animationend", settle);
    document.addEventListener("animationcancel", settle);
    const compare = document.getElementById("compare");
    const range = document.getElementById("compare-range");

    // The native range stays operable by keyboard, screen readers and touch.
    if (compare && range) {
      range.addEventListener("keydown", () =>
        compare.classList.add("key-focus"),
      );
      range.addEventListener("blur", () =>
        compare.classList.remove("key-focus", "pointer-focus"),
      );
      const left = compare.querySelector(".before-label");
      const right = compare.querySelector(".after-label");
      let width, minLeft, minRight;
      const measure = () => {
        width = compare.clientWidth;
        minLeft = left.offsetLeft + left.offsetWidth + 6;
        minRight = right.offsetLeft - 6;
        sync();
      };
      const sync = () => {
        const min = Number(range.min) || 0;
        const max = Number(range.max) || 100;
        const value = Number(range.value);
        const fraction = Math.max(
          0,
          Math.min(1, (value - min) / (max - min || 1)),
        );
        const percent = Math.round(fraction * 100);
        compare.style.setProperty("--split", `${fraction * 100}%`);
        const x = width * fraction;
        left.style.visibility = x >= minLeft ? "visible" : "hidden";
        right.style.visibility = x <= minRight ? "visible" : "hidden";
        compare.style.setProperty(
          "--offset",
          Math.min(width - 22, Math.max(22, x)) - x + "px",
        );
        range.setAttribute(
          "aria-valuetext",
          `${percent}% ${left.textContent}, ${100 - percent}% ${right.textContent}`,
        );
      };
      if (
        !range.hasAttribute("aria-label") &&
        !range.labels?.length &&
        !range.hasAttribute("aria-labelledby")
      ) {
        range.setAttribute("aria-label", "Compare Minecraft and VoxGlint");
      }
      // Follow actual motion. A stationary handle should settle even with the pointer held.
      const reduced = window.matchMedia("(prefers-reduced-motion: reduce)");
      let fade,
        previous = range.valueAsNumber;
      range.addEventListener("input", () => {
        sync();
        const next = range.valueAsNumber;
        if (next === previous) return;
        if (!reduced.matches) {
          compare.dataset.direction = next > previous ? "right" : "left";
          clearTimeout(fade);
          fade = setTimeout(() => delete compare.dataset.direction, 400);
        }
        previous = next;
      });
      range.addEventListener("change", sync);
      measure();
      if (typeof ResizeObserver === "function")
        new ResizeObserver(measure).observe(compare);
      else window.addEventListener("resize", measure);

      // Clicking the rendered scene also moves the divider. Do not supplant
      // interactions on the native range or any other interactive descendants.
      let activePointer = null,
        touch = null;
      const move = (event) => {
        const rect = compare.getBoundingClientRect();
        if (!rect.width) return;
        const fraction = Math.max(
          0,
          Math.min(1, (event.clientX - rect.left) / rect.width),
        );
        const min = Number(range.min) || 0;
        const max = Number(range.max) || 100;
        range.value = String(min + fraction * (max - min));
        range.dispatchEvent(new Event("input", { bubbles: true }));
      };
      compare.addEventListener("pointerdown", (event) => {
        if (
          !event.isPrimary ||
          (event.button !== 0 && event.pointerType !== "touch") ||
          event.target.closest("a, button, select, textarea, [contenteditable]")
        )
          return;
        compare.classList.remove("key-focus");
        compare.classList.add("pointer-focus");
        activePointer = event.pointerId;
        compare.setPointerCapture?.(activePointer);
        if (event.pointerType === "touch") {
          touch = event;
          return;
        }
        move(event);
        range.focus({ preventScroll: true });
        // Preserve ordinary vertical touch scrolling.
        if (event.pointerType !== "touch") event.preventDefault();
      });
      compare.addEventListener("pointermove", (event) => {
        if (event.pointerId !== activePointer) return;
        if (touch) {
          const dx = Math.abs(event.clientX - touch.clientX),
            dy = Math.abs(event.clientY - touch.clientY);
          if (Math.max(dx, dy) < 7) return;
          touch = null;
          if (dy > dx) {
            activePointer = null;
            return;
          }
        }
        move(event);
      });
      const stop = (event) => {
        if (event.pointerId !== activePointer) return;
        if (event.type === "pointerup") move(event);
        touch = null;
        activePointer = null;
        range.dispatchEvent(new Event("change", { bubbles: true }));
      };
      compare.addEventListener("pointerup", stop);
      compare.addEventListener("pointercancel", stop);
      compare.addEventListener("lostpointercapture", stop);
    }

    // A modest menu rather than a modal: aria-expanded and the .is-open class
    // are the CSS hooks. aria-controls ties the button to the navigation list.
    const toggle = document.getElementById("menu-toggle");
    const nav = document.getElementById("nav-links");
    if (toggle && nav) {
      const setMenu = (open) => {
        header.classList.toggle("menu-open", open);
        toggle.setAttribute("aria-expanded", String(open));
        toggle.classList.toggle("is-open", open);
        nav.classList.toggle("is-open", open);
        nav.classList.toggle("open", open);
        nav.dataset.open = String(open);
      };
      const opened = () => toggle.getAttribute("aria-expanded") === "true";
      toggle.setAttribute("aria-controls", nav.id);
      setMenu(false);
      onMediaChange(matchMedia("(max-width: 760px)"), () => setMenu(false));
      document.addEventListener("focusin", (event) => {
        if (opened() && !event.target.closest(".header")) setMenu(false);
      });
      toggle.addEventListener("click", () => setMenu(!opened()));
      nav.addEventListener("click", (event) => {
        const anchor = event.target.closest("a");
        if (!anchor && !event.target.closest("button")) return;
        const wasOpen = opened();
        setMenu(false);
        if (wasOpen && anchor?.getAttribute("href")?.startsWith("#")) {
          const destination = document.getElementById(
            anchor.getAttribute("href").slice(1),
          );
          if (destination) {
            const heading =
              destination.querySelector("h1, h2, h3") || destination;
            heading.setAttribute("tabindex", "-1");
            heading.focus({ preventScroll: true });
          }
        }
      });
      document.addEventListener("click", (event) => {
        if (
          opened() &&
          !nav.contains(event.target) &&
          !toggle.contains(event.target)
        )
          setMenu(false);
      });
      document.addEventListener("keydown", (event) => {
        if (event.key === "Escape" && opened()) {
          setMenu(false);
          toggle.focus({ preventScroll: true });
        }
      });
    }

    // Filtering hides entire gallery cards (not just the thumbnail), so
    // keyboard navigation and the accessibility tree match the visible grid.
    const filterButtons = [
      ...document.querySelectorAll("[data-gallery-filter]"),
    ];
    const galleryCards = [
      ...document.querySelectorAll("[data-gallery-category]"),
    ];
    const filterGallery = (filter, animate = false) => {
      filter = filter.trim().toLowerCase();
      filterButtons.forEach((button) => {
        const current = (button.dataset.galleryFilter || "all")
          .trim()
          .toLowerCase();
        const active = filter === current;
        button.classList.toggle("is-active", active);
        button.setAttribute("aria-pressed", String(active));
      });
      let stagger = 0;
      galleryCards.forEach((card) => {
        const categories = (card.dataset.galleryCategory || "")
          .toLowerCase()
          .split(/[\s,|]+/);
        const wasHidden = card.hidden;
        card.hidden = filter !== "all" && !categories.includes(filter);
        if (card.hidden) activeMotion.get(card)?.cancel();
        if (animate && wasHidden && !card.hidden) {
          motion(
            card,
            [
              { opacity: 0.72, transform: "translateY(5px)" },
              { opacity: 1, transform: "translateY(0)" },
            ],
            230,
            Math.min(stagger++ * 18, 72),
          );
        }
      });
    };
    filterButtons.forEach((button) => {
      button.addEventListener("click", () =>
        filterGallery(button.dataset.galleryFilter || "all", true),
      );
    });
    if (filterButtons.length) {
      const requested = new URLSearchParams(location.search).get("view");
      const initial = filterButtons.find(
        (button) => button.dataset.galleryFilter === requested,
      );
      filterGallery(initial?.dataset.galleryFilter || "all");
    }

    const dialog = document.getElementById("gallery-dialog");
    const preview = document.getElementById("gallery-preview");
    const caption = document.getElementById("gallery-caption");
    if (dialog && preview && typeof dialog.showModal === "function") {
      let origin = null;
      let current = null;
      const previous = document.getElementById("gallery-prev");
      const next = document.getElementById("gallery-next");
      const visibleItems = () =>
        [...document.querySelectorAll("[data-gallery-src]")].filter(
          (item) => item.dataset.gallerySrc && !item.closest("[hidden]"),
        );
      const show = (item) => {
        if (!item?.dataset.gallerySrc) return;
        document.getElementById("open-frame").href = item.href;
        const detail =
          item.dataset.galleryCaption || item.getAttribute("aria-label") || "";
        const switched = dialog.open && current && current !== item;
        current = item;
        document.getElementById("number").textContent =
          visibleItems().indexOf(item) + 1 + " / " + visibleItems().length;

        // Keep the already decoded thumbnail visible while fetching the
        // 1440p photo. Only the most recent selection may finish the fade.
        const thumb = item.querySelector("img");
        const stage = preview.parentElement;
        const haveThumb = thumb?.complete && thumb.naturalWidth;
        stage.style.backgroundImage = haveThumb
          ? "url(" + JSON.stringify(thumb.currentSrc) + ")"
          : "";
        activeMotion.get(preview)?.cancel();
        preview.style.opacity = haveThumb ? "0" : "";
        preview.setAttribute("aria-busy", "true");
        preview.alt = item.dataset.galleryAlt || detail;
        if (caption) caption.textContent = detail;
        preview.onload = () => {
          if (current !== item) return;
          preview.removeAttribute("aria-busy");
          preview.style.opacity = "";
          if (switched || haveThumb)
            motion(
              preview,
              [{ opacity: haveThumb ? 0 : 0.8 }, { opacity: 1 }],
              230,
            );
        };
        preview.onerror = () => {
          if (current !== item) return;
          preview.removeAttribute("aria-busy");
          if (caption)
            caption.textContent =
              detail +
              (document.documentElement.lang === "zh-CN"
                ? " · 原图加载失败"
                : " · Full image unavailable");
        };
        preview.src = item.dataset.gallerySrc;
        const disabled = visibleItems().length < 2;
        for (const control of [previous, next]) {
          if (control) {
            control.disabled = disabled;
            control.setAttribute("aria-disabled", String(disabled));
          }
        }
      };
      const step = (direction) => {
        const items = visibleItems();
        if (items.length < 2) return;
        const index = items.indexOf(current);
        const nextIndex =
          index < 0
            ? direction < 0
              ? items.length - 1
              : 0
            : (index + direction + items.length) % items.length;
        show(items[nextIndex]);
      };
      const restore = () => {
        if (origin && !origin.closest("[hidden]"))
          origin.focus({ preventScroll: true });
        origin = null;
        current = null;
        preview.onload = preview.onerror = null;
        preview.removeAttribute("aria-busy");
        preview.parentElement.style.backgroundImage = "";
        preview.style.opacity = "";
        activeMotion.get(preview)?.cancel();
      };
      const close = () => {
        if (typeof dialog.close === "function") dialog.close();
        else {
          dialog.removeAttribute("open");
          restore();
        }
      };
      document.querySelectorAll("[data-gallery-src]").forEach((button) => {
        button.addEventListener("click", (event) => {
          if (
            !button.dataset.gallerySrc ||
            event.ctrlKey ||
            event.metaKey ||
            event.shiftKey ||
            event.altKey
          )
            return;
          event.preventDefault();
          origin = button;
          show(button);
          if (dialog.open) return;
          if (typeof dialog.showModal === "function") dialog.showModal();
          else dialog.setAttribute("open", "");
          dialog
            .querySelector("[data-close-dialog]")
            ?.focus({ preventScroll: true });
        });
      });
      previous?.addEventListener("click", () => step(-1));
      next?.addEventListener("click", () => step(1));
      dialog.querySelectorAll("[data-close-dialog]").forEach((button) => {
        button.addEventListener("click", close);
      });
      dialog.addEventListener("click", (event) => {
        // Only a hit on the backdrop, not dialog padding or content, closes.
        if (event.target !== dialog) return;
        const r = dialog.getBoundingClientRect();
        if (
          event.clientX < r.left ||
          event.clientX > r.right ||
          event.clientY < r.top ||
          event.clientY > r.bottom
        )
          close();
      });
      let start;
      preview.addEventListener(
        "touchstart",
        (e) => {
          start = e.touches.length === 1 ? e.touches[0] : null;
        },
        { passive: true },
      );
      preview.addEventListener("touchend", (e) => {
        if (!start) return;
        const end = e.changedTouches[0],
          x = end.clientX - start.clientX;
        if (
          Math.abs(x) > 55 &&
          Math.abs(x) > Math.abs(end.clientY - start.clientY) * 1.5
        )
          step(x < 0 ? 1 : -1);
        start = null;
      });
      dialog.addEventListener("close", restore);
      dialog.addEventListener("keydown", (event) => {
        if (event.key === "Escape" && typeof dialog.close !== "function")
          close();
        if (
          !dialog.open ||
          event.altKey ||
          event.ctrlKey ||
          event.metaKey ||
          event.shiftKey ||
          event.target.matches("input, textarea, select, [contenteditable]")
        )
          return;
        if (event.key === "ArrowLeft" || event.key === "ArrowRight") {
          event.preventDefault();
          step(event.key === "ArrowLeft" ? -1 : 1);
        }
      });
    }
  };

  if (document.readyState === "loading")
    document.addEventListener("DOMContentLoaded", init, { once: true });
  else init();
})();
