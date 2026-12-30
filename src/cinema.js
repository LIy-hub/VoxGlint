(() => {
  const $ = (q) => document.querySelector(q);
  const zh = document.documentElement.lang === "zh-CN";
  const hero = $(".hero"),
    film = $(".film"),
    player = film.querySelector("video");
  const keys = [...document.querySelectorAll("[data-scene]")],
    toggle = $(".playback");
  const portrait = matchMedia("(orientation:portrait)"),
    reduced = matchMedia("(prefers-reduced-motion:reduce)");
  const sources = hero.dataset.assets;
  const compactLabel = matchMedia("(max-width:760px)");
  const paintScene = () => {
    $("#shot").textContent = compactLabel.matches
      ? keys[active].dataset.short
      : keys[active].getAttribute("aria-label");
  };
  let automatic = !reduced.matches && !navigator.connection?.saveData;
  let active = 0,
    visible = false,
    reel = $(".reel"),
    queued;
  const runnable = () => automatic && visible && !document.hidden && !film.open;
  function paint() {
    $("#shot").setAttribute("aria-live", automatic ? "off" : "polite");
    toggle.setAttribute(
      "aria-label",
      automatic
        ? zh
          ? "暂停场景播放"
          : "Pause scenes"
        : zh
          ? "播放场景"
          : "Play scenes",
    );
    toggle.classList.toggle("stopped", !automatic);
  }
  function stage(i, preload) {
    const v = document.createElement("video");
    v.muted = true;
    v.playsInline = true;
    v.setAttribute("aria-hidden", "true");
    v.preload = preload;
    v.className = "reel";
    const path =
      sources +
      keys[i].dataset.scene +
      "-" +
      (portrait.matches ? "tall" : "wide");
    const initial = hero.querySelector(".poster img").currentSrc;
    const sameView =
      i === 0 &&
      initial &&
      initial.startsWith(new URL(path + ".", document.baseURI).href);
    // On initial load the picture already covers the hero. Wait for its own
    // format selection, avoiding an extra WebP on slow networks.
    if (sameView) v.poster = initial;
    else if (i !== 0 || reel.hasAttribute("src")) v.poster = path + ".webp";
    v.src = path + ".mp4";
    return v;
  }
  // When a page opens on moving footage, show its matching first frame
  // until both the decoder and the page are ready. Keep a hard limit for
  // mobile clients that only load metadata before the first play().
  const warming = new WeakSet();
  function warmOpening(clip, start) {
    if (reduced.matches || navigator.connection?.saveData) return;
    clip.preload = "auto";
    warming.add(clip);
    let first, previous;
    function finish() {
      clearTimeout(deadline);
      if (warming.delete(clip) && clip.isConnected && !clip.error) start();
    }
    function check(time) {
      if (!warming.has(clip) || !clip.isConnected || clip.error)
        return finish();
      if (
        clip.readyState >= 3 &&
        clip.buffered.length &&
        clip.buffered.end(0) >= 0.8
      ) {
        if (!previous || time - previous > 50) first = time;
        if (time - first >= 120) return finish();
        previous = time;
      } else previous = undefined;
      requestAnimationFrame(check);
    }
    const deadline = setTimeout(finish, 1500);
    requestAnimationFrame(check);
  }
  // A buffered video can fire 'playing' before its first paint. Give the
  // blend explicit endpoints so that even a warm cache gets the same cut.
  function revealVideo(clip, state, duration) {
    if (clip.classList.contains(state)) return;
    clip.classList.add(state);
    if (!reduced.matches && clip.animate) {
      clip.animate([{ opacity: 0 }, { opacity: 1 }], {
        duration,
        easing: "ease-in-out",
      });
    }
  }
  function discard(v) {
    v.onplaying = v.onended = v.onerror = v.ontimeupdate = null;
    v.pause();
    v.removeAttribute("src");
    v.load();
    v.remove();
  }
  function clearQueue() {
    if (queued) discard(queued.video);
    queued = null;
  }
  function sync() {
    paint();
    if (!runnable()) {
      for (const video of hero.querySelectorAll(".reel")) video.pause();
      clearQueue();
      return;
    }
    if (!reel.hasAttribute("src")) {
      select(active);
      return;
    }
    if (warming.has(reel)) return;
    const playing = reel;
    playing.play().catch((e) => {
      if (playing !== reel || e.name === "AbortError") return;
      automatic = false;
      if (playing.poster) playing.onplaying?.();
      paint();
    });
  }
  function select(index, overlap = false) {
    active = (index + keys.length) % keys.length;
    const old = reel;
    if (!overlap) old.pause();
    if (queued?.index !== active) clearQueue();
    const v = queued?.video ?? stage(active, "none");
    queued = null;
    reel = v;
    keys.forEach((el, i) => {
      el.setAttribute("aria-pressed", i === active);
      el.style.setProperty("--progress", i < active ? 1 : 0);
    });
    $("#counter").textContent = String(active + 1).padStart(2, "0");
    paintScene();
    old.after(v);
    const reveal = () => {
      if (v !== reel || v.classList.contains("playing")) return;
      revealVideo(v, "playing", 850);
      setTimeout(
        () => {
          if (!v.isConnected) return;
          for (const item of hero.querySelectorAll(".reel")) {
            if (item === v) break;
            discard(item);
          }
        },
        reduced.matches ? 0 : 920,
      );
    };
    // Under normal playback the incoming clip is already decoded. Avoid
    // showing its still over moving footage when both players are ready.
    if (!overlap && v.poster) {
      const frame = new Image();
      frame.onload = reveal;
      frame.src = v.poster;
    }
    v.onplaying = reveal;
    v.onerror = () => {
      if (v === reel) {
        automatic = false;
        paint();
        toggle.hidden = true;
        if (v.poster) reveal();
      }
    };
    toggle.hidden = false;
    v.onended = () => {
      if (v === reel && automatic) select(active + 1);
    };
    v.ontimeupdate = () => {
      if (v !== reel || !v.duration) return;
      keys[active].style.setProperty("--progress", v.currentTime / v.duration);
      if (!runnable()) return;
      const remaining = v.duration - v.currentTime;
      if (remaining < 2.3 && !queued) {
        const index = (active + 1) % keys.length;
        queued = { index, video: stage(index, "auto") };
      }
      if (
        !reduced.matches &&
        remaining <= 0.94 &&
        queued?.video.readyState >= 3
      ) {
        select(queued.index, true);
      }
    };
    if (!old.hasAttribute("src") && runnable())
      warmOpening(v, () => {
        if (reel === v) sync();
      });
    sync();
  }
  keys.forEach((btn, i) => (btn.onclick = () => select(i)));
  $(".next").onclick = () => select(active + 1);
  $(".prev").onclick = () => select(active - 1);
  toggle.onclick = () => {
    warming.delete(reel);
    automatic = !automatic;
    sync();
  };
  // Follow horizontal intent only. Leave native scrolling and zoom intact.
  function swipe(region, move) {
    let start;
    region.addEventListener(
      "touchstart",
      (event) => {
        start =
          event.touches.length === 1 && !event.target.closest("button,a")
            ? event.touches[0]
            : null;
      },
      { passive: true },
    );
    region.addEventListener(
      "touchcancel",
      () => {
        start = null;
      },
      { passive: true },
    );
    region.addEventListener(
      "touchend",
      (event) => {
        if (!start) return;
        const end = event.changedTouches[0];
        const dx = end.clientX - start.clientX,
          dy = end.clientY - start.clientY;
        start = null;
        if (Math.abs(dx) > 55 && Math.abs(dx) > Math.abs(dy) * 1.55)
          move(dx < 0 ? 1 : -1);
      },
      { passive: true },
    );
  }
  swipe(hero, (step) => select(active + step));
  reduced.onchange = () => {
    if (reduced.matches) {
      automatic = false;
      sync();
    }
  };
  compactLabel.onchange = paintScene;
  paintScene();
  portrait.onchange = () => {
    clearQueue();
    if (reel.hasAttribute("src")) select(active);
  };
  const heroObserver = new IntersectionObserver(([entry]) => {
    visible = entry.isIntersecting;
    sync();
  });
  const landing = document.getElementById(location.hash.slice(1));
  if (landing && !hero.contains(landing)) {
    // Let native fragment navigation settle before testing hero visibility.
    const observe = () =>
      requestAnimationFrame(() =>
        requestAnimationFrame(() => heroObserver.observe(hero)),
      );
    if (document.readyState === "complete") observe();
    else addEventListener("load", observe, { once: true });
  } else heroObserver.observe(hero);
  document.addEventListener("visibilitychange", sync);
  paint();
  const screen = $(".screen"),
    run = $(".run-film"),
    seek = $("#seek"),
    volume = $(".volume"),
    expand = $(".fullscreen");
  const label = (btn, en, cn) => btn.setAttribute("aria-label", zh ? cn : en);
  const clock = (n) =>
    Math.floor(n / 60) + ":" + String(Math.floor(n % 60)).padStart(2, "0");
  const separateControls = matchMedia(
    "(max-width:640px) and (min-height:520px) and (orientation:portrait)",
  );
  separateControls.onchange = wake;
  let idle;
  function wake() {
    clearTimeout(idle);
    screen.classList.remove("quiet");
    if (
      !player.paused &&
      player.readyState >= 3 &&
      (!separateControls.matches || document.fullscreenElement === screen)
    )
      idle = setTimeout(() => screen.classList.add("quiet"), 2400);
  }
  function drawPlayer() {
    const paused = player.paused;
    screen.classList.toggle("running", !paused);
    if (paused) label(run, "Play", "播放");
    else label(run, "Pause", "暂停");
    volume.classList.toggle("muted", player.muted);
    if (player.muted) label(volume, "Unmute", "取消静音");
    else label(volume, "Mute", "静音");
    wake();
  }
  function showTime(n) {
    $(".runtime").textContent = clock(n);
    seek.value = String(n);
    seek.setAttribute("aria-valuetext", clock(n) + " / " + clock(+seek.max));
    seek.style.setProperty("--played", (n / Number(seek.max)) * 100 + "%");
  }
  function play() {
    if (loadedCompact !== compact || player.error) loadFilm();
    player.play().catch((e) => {
      drawPlayer();
      if (e.name !== "AbortError" && e.name !== "NotAllowedError")
        $(".film-error").hidden = false;
    });
  }
  for (const event of ["play", "pause", "volumechange", "ended"])
    player.addEventListener(event, drawPlayer);
  let resumeAt = 0;
  player.addEventListener("playing", wake);
  player.onloadedmetadata = () => {
    seek.max = String(player.duration);
    $(".length").textContent = clock(player.duration);
    if (resumeAt > 0) player.currentTime = Math.min(resumeAt, player.duration);
    showTime(resumeAt || player.currentTime);
  };
  player.ontimeupdate = () => {
    // A new stream can briefly report the first decoded frame before its seek settles.
    if (resumeAt && player.currentTime < resumeAt - 0.15) return;
    resumeAt = 0;
    showTime(player.currentTime);
  };
  function seekTo(target) {
    resumeAt = player.readyState ? 0 : target;
    player.currentTime = target;
    showTime(target);
    wake();
  }
  seek.oninput = () => seekTo(Number(seek.value));
  run.onclick = () => (player.paused ? play() : player.pause());
  player.onclick = () => {
    if (
      screen.classList.contains("quiet") &&
      matchMedia("(pointer: coarse)").matches
    )
      wake();
    else run.click();
  };
  volume.onclick = () => {
    player.muted = !player.muted;
  };
  screen.onpointermove = wake;
  screen.onfocusin = wake;
  const nativeFull = () => player.webkitEnterFullscreen?.();
  if (!document.fullscreenEnabled && !player.webkitEnterFullscreen)
    expand.hidden = true;
  expand.onclick = async () => {
    if (document.fullscreenElement) await document.exitFullscreen();
    else if (document.fullscreenEnabled) {
      try {
        await screen.requestFullscreen();
      } catch {
        if (player.webkitEnterFullscreen) nativeFull();
        else expand.hidden = true;
      }
    } else nativeFull();
  };
  document.addEventListener("fullscreenchange", () => {
    const full = document.fullscreenElement === screen;
    expand.classList.toggle("expanded", full);
    if (full) label(expand, "Exit full screen", "退出全屏");
    else label(expand, "Full screen", "全屏");
    wake();
  });
  film.onkeydown = (e) => {
    if (e.altKey || e.ctrlKey || e.metaKey || e.target === seek) return;
    if (e.key === "ArrowRight" || e.key === "ArrowLeft") {
      const time =
        (resumeAt || player.currentTime) + (e.key === "ArrowRight" ? 5 : -5);
      seekTo(Math.max(0, Math.min(Number(seek.max), time)));
    } else if (e.key === " " && !e.target.matches(".screen-tools button"))
      run.click();
    else if (e.key.toLowerCase() === "m") volume.click();
    else if (e.key.toLowerCase() === "f") expand.click();
    else return;
    wake();
    e.preventDefault();
  };

  const watch = $(".watch");
  const quality = $(".film-quality");
  const loading = $(".film-loading");
  const failure = $(".film-error");
  let compact =
    Boolean(navigator.connection?.saveData) ||
    (matchMedia("(pointer: coarse)").matches &&
      Math.min(innerWidth, innerHeight) <= 760);
  let loadedCompact, loadingTimer;
  function ready() {
    clearTimeout(loadingTimer);
    loading.hidden = true;
  }
  function waiting() {
    clearTimeout(idle);
    screen.classList.remove("quiet");
    clearTimeout(loadingTimer);
    loadingTimer = setTimeout(() => {
      if (film.open && !player.error && player.readyState < 3)
        loading.hidden = false;
    }, 450);
  }
  for (const event of ["waiting", "loadstart", "seeking"])
    player.addEventListener(event, waiting);
  for (const event of ["canplay", "playing", "seeked", "ended"])
    player.addEventListener(event, ready);
  function labelQuality() {
    quality.textContent = compact
      ? zh
        ? "高清"
        : "HD"
      : zh
        ? "原画"
        : "Full HD";
    const prompt = compact
      ? zh
        ? "切换至原画"
        : "Switch to Full HD"
      : zh
        ? "切换至高清，减少流量"
        : "Switch to HD to use less data";
    quality.title = prompt;
    quality.setAttribute("aria-label", quality.textContent + " · " + prompt);
  }
  labelQuality();
  function loadFilm() {
    ready();
    failure.hidden = true;
    if (!resumeAt && player.readyState >= 1)
      resumeAt = player.ended ? 0 : player.currentTime;
    loadedCompact = compact;
    player.preload = "auto";
    player.src = compact ? watch.dataset.mobileSrc : watch.href;
  }
  quality.onclick = () => {
    compact = !compact;
    labelQuality();
    // While paused keep the exact frame on screen. Fetch the selected track on play.
    if (!player.paused) play();
    else wake();
  };
  watch.addEventListener("click", (e) => {
    if (e.metaKey || e.ctrlKey || !film.showModal) return;
    e.preventDefault();
    film.showModal();
    sync();
    play();
  });
  player.addEventListener("error", () => {
    ready();
    failure.hidden = false;
  });
  film.querySelector("button").onclick = () => film.close();
  film.onclick = (e) => {
    if (e.target === film) film.close();
  };
  film.onclose = () => {
    player.pause();
    ready();
    clearTimeout(idle);
    sync();
  };
  // Architecture studies share a single visible stage. Cue just the next
  // chapter near a cut, and only while the user can actually see the film.
  function initStructures(region) {
    const buttons = [...region.querySelectorAll("[data-building]")];
    const frame = region.querySelector(".landmark-frame");
    const view = region.querySelector(".landmark-media");
    const caption = region.querySelector(".landmark-caption");
    const toggle = region.querySelector(".landmark-toggle");
    let active = 0,
      displayed = 0,
      pending,
      video,
      fade,
      next,
      outgoing,
      releaseTimer;
    let visible = false,
      automatic = !reduced.matches && !navigator.connection?.saveData;
    let failed = false,
      firstPlay = true;
    const canPlay = () =>
      automatic && visible && !document.hidden && !film.open;
    function paint() {
      toggle.classList.toggle("running", automatic);
      label(
        toggle,
        failed ? "Retry video" : automatic ? "Pause scene" : "Play scene",
        failed ? "重新播放镜头" : automatic ? "暂停镜头" : "播放镜头",
      );
    }
    function indicate(index) {
      active = index;
      buttons.forEach((button, i) => {
        button.setAttribute("aria-pressed", i === active);
        button.style.removeProperty("--played");
      });
    }
    function camera(index) {
      const { movie, compact } = buttons[index].dataset;
      const clip = document.createElement("video");
      clip.muted = true;
      clip.playsInline = true;
      clip.setAttribute("aria-hidden", "true");
      clip.preload = "auto";
      clip.src =
        frame.clientWidth <= 760 || navigator.connection?.saveData
          ? compact
          : movie;
      return clip;
    }
    function still(index) {
      const { caption: text, still: src } = buttons[index].dataset;
      const image = new Image(1600, 900);
      image.alt = text;
      image.src = src;
      return image;
    }
    function clearNext() {
      if (next) discard(next.video);
      next = null;
    }
    function finishCut() {
      clearTimeout(releaseTimer);
      if (outgoing) discard(outgoing);
      outgoing = null;
    }
    function sync() {
      paint();
      if (!canPlay() || pending) {
        video?.pause();
        finishCut();
        clearNext();
        return;
      }
      if (!video) {
        const clip =
          next?.index === active && !next.video.error
            ? next.video
            : camera(active);
        if (next?.video === clip) next = null;
        else clearNext();
        video = clip;
        // The still and the decoded frame have the same composition. Paint
        // frame zero before the first automatic advance; dissolve only when
        // the previous camera is still in motion.
        if (!outgoing) {
          const show = () => clip.classList.add("ready");
          if (clip.readyState >= 2) show();
          else clip.addEventListener("loadeddata", show, { once: true });
        }
        view.append(clip);
        clip.onplaying = () => {
          if (video !== clip) return;
          if (!canPlay() || pending) {
            clip.pause();
            return;
          }
          if (outgoing) revealVideo(clip, "ready", 380);
          else clip.classList.add("ready");
          if (outgoing) {
            clearTimeout(releaseTimer);
            releaseTimer = setTimeout(finishCut, 440);
          }
        };
        clip.ontimeupdate = () => {
          if (video !== clip || pending || !clip.duration) return;
          buttons[active].style.setProperty(
            "--played",
            clip.currentTime / clip.duration,
          );
          if (
            !canPlay() ||
            reduced.matches ||
            navigator.connection?.saveData ||
            clip.paused
          )
            return;
          const remaining = clip.duration - clip.currentTime;
          if (remaining < 1.85 && !next) {
            const index = (active + 1) % buttons.length;
            const entry = (next = {
              index,
              video: camera(index),
              image: still(index),
            });
            entry.image.decode().then(
              () => (entry.decoded = true),
              () => (entry.decoded = false),
            );
          }
          if (
            remaining <= 0.62 &&
            next?.decoded &&
            !next.video.error &&
            next.video.readyState >= 3
          )
            select(next.index, true);
        };
        clip.onended = () => {
          if (video === clip && !pending && canPlay()) select(active + 1);
        };
        clip.onerror = () => {
          if (video !== clip || pending) return;
          failed = true;
          automatic = false;
          video = null;
          discard(clip);
          sync();
        };
        if (firstPlay) {
          firstPlay = false;
          warmOpening(clip, () => {
            if (video === clip) sync();
          });
        }
      }
      if (warming.has(video)) return;
      const current = video;
      current.play().catch((error) => {
        if (video !== current || error.name === "AbortError") return;
        automatic = false;
        sync();
      });
    }

    function select(index, rolling = false) {
      index = (index + buttons.length) % buttons.length;
      if (index === active) return;
      fade?.cancel();
      fade = null;
      pending?.remove();
      finishCut();
      if (next?.index !== index) clearNext();
      const photo = next?.image ?? still(index);
      pending = photo;
      failed = false;
      indicate(index);
      paint();
      // A fast swipe may overtake another request. Never replace the current
      // pixels with a loading image, or let a late response undo a selection.
      const settle = () => {
        if (pending !== photo) return;
        fade = null;
        pending = null;
        displayed = active;
        caption.textContent = photo.alt;
        if (rolling && canPlay() && video) {
          outgoing = video;
          outgoing.onended = outgoing.ontimeupdate = outgoing.onerror = null;
          view.querySelector("img").replaceWith(photo);
        } else {
          if (video) discard(video);
          view.replaceChildren(photo);
        }
        video = null;
        sync();
      };
      if (rolling && next?.decoded) return settle();
      video?.pause();
      photo.decode().then(
        () => {
          if (pending !== photo) return;
          if (reduced.matches || !photo.animate) return settle();
          view.append(photo);
          fade = photo.animate([{ opacity: 0 }, { opacity: 1 }], {
            duration: 320,
            easing: "ease-out",
          });
          fade.onfinish = settle;
        },
        () => {
          if (pending !== photo) return;
          pending = null;
          indicate(displayed);
          automatic = false;
          caption.textContent = zh
            ? "画面加载失败，请重新选择建筑。"
            : "This view failed to load. Select the scene to retry.";
          sync();
        },
      );
    }
    // Chromium may suppress the click immediately after a fast horizontal
    // swipe. Accept a stationary, primary touch release on a scene button.
    // A subsequent native click is harmless because selection is idempotent.
    let press;
    buttons.forEach((button, i) => {
      button.addEventListener("click", () => select(i));
      button.addEventListener("pointerdown", (e) => {
        press = e.pointerType === "touch" && e.isPrimary ? e : null;
      });
      button.addEventListener("pointercancel", () => {
        press = null;
      });
      button.addEventListener("pointerup", (e) => {
        const start = press;
        press = null;
        if (
          !start ||
          e.pointerId !== start.pointerId ||
          start.target !== e.target
        )
          return;
        if (
          Math.hypot(e.clientX - start.clientX, e.clientY - start.clientY) < 8
        )
          select(i);
      });
    });
    swipe(frame, (delta) => select(active + delta));
    toggle.hidden = false;
    toggle.onclick = () => {
      warming.delete(video);
      automatic = !automatic;
      failed = false;
      sync();
    };
    paint();
    // Native lazy loading can fetch the full poster several screens early.
    // Use the tiny print until the reader approaches this section.
    const posterObserver = new IntersectionObserver(
      ([entry]) => {
        if (!entry.isIntersecting) return;
        posterObserver.disconnect();
        if (active !== 0 || view.querySelector("img")) return;
        const first = still(0);
        first.onerror = () => {
          first.hidden = true;
          if (first.isConnected && active === 0 && !video)
            caption.textContent = zh
              ? "海底神殿预览加载失败，可播放镜头或切换建筑。"
              : "The preview failed to load. Play the scene or choose another structure.";
        };
        view.prepend(first);
      },
      { rootMargin: "900px 0px" },
    );
    posterObserver.observe(frame);
    const updateVisibility = ([entry]) => {
      visible = entry.isIntersecting && entry.intersectionRatio >= 0.25;
      sync();
    };
    new IntersectionObserver(updateVisibility, {
      threshold: [0, 0.25],
    }).observe(frame);
    document.addEventListener("visibilitychange", sync);
    reduced.addEventListener?.("change", () => {
      if (reduced.matches) {
        automatic = false;
        sync();
      }
    });
    new MutationObserver(sync).observe(film, {
      attributes: true,
      attributeFilter: ["open"],
    });
  }
  const structures = $("#structures");
  if (structures) initStructures(structures);

  const exhibit = $(".exhibit");
  const tabs = [...document.querySelectorAll(".scene-tabs button")];
  const panels = tabs.map((btn) =>
    document.getElementById(btn.getAttribute("aria-controls")),
  );
  let panel = 0;
  function releaseFrame(image) {
    image.onload = image.onerror = null;
    image.onanimationend = image.onanimationcancel = null;
    image.classList.remove("arriving");
  }
  function showPanel(index) {
    if (panel === index) return;
    // Keep the last decoded frame underneath the new scene on slow connections.
    const previous = panels[panel].querySelector("img");
    if (previous.complete && previous.naturalWidth && previous.currentSrc) {
      exhibit.style.backgroundImage =
        "url(" + JSON.stringify(previous.currentSrc) + ")";
      exhibit.style.backgroundPosition =
        getComputedStyle(previous).objectPosition;
    }
    releaseFrame(previous);
    panels[panel].hidden = true;
    panels[panel].classList.remove("selected");
    tabs[panel].setAttribute("aria-pressed", "false");
    panel = index;
    const article = panels[index],
      image = article.querySelector("img");
    tabs[index].setAttribute("aria-pressed", "true");
    article.hidden = false;
    article.classList.add("selected");
    function clearPrevious() {
      if (panel !== index) return;
      exhibit.style.backgroundImage = "";
      exhibit.style.backgroundPosition = "";
      releaseFrame(image);
    }
    function reveal() {
      image.onload = image.onerror = null;
      if (panel !== index) return;
      if (!image.naturalWidth || reduced.matches) return clearPrevious();
      image.onanimationend = image.onanimationcancel = clearPrevious;
      image.classList.add("arriving");
    }
    if (image.complete) reveal();
    else {
      image.onload = reveal;
      image.onerror = clearPrevious;
      image.loading = "eager";
    }
  }
  tabs.forEach((btn, index) => {
    btn.onclick = () => showPanel(index);
  });
  swipe(exhibit, (step) =>
    showPanel((panel + step + tabs.length) % tabs.length),
  );
})();
