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
  let automatic = !reduced.matches && !navigator.connection?.saveData;
  let active = 0,
    visible = false,
    reel = $(".reel"),
    queued;
  const runnable = () => automatic && visible && !document.hidden && !film.open;
  function paint() {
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
    v.poster = path + ".webp";
    v.src = path + ".mp4";
    return v;
  }
  function sync() {
    paint();
    if (!runnable()) {
      reel.pause();
      return;
    }
    if (!reel.hasAttribute("src")) {
      select(active);
      return;
    }
    const playing = reel;
    playing.play().catch((e) => {
      if (playing !== reel || e.name === "AbortError") return;
      automatic = false;
      paint();
    });
  }
  function select(index) {
    active = (index + keys.length) % keys.length;
    const old = reel;
    old.pause();
    const v = queued?.index === active ? queued.video : stage(active, "none");
    queued = null;
    reel = v;
    keys.forEach((el, i) => {
      el.setAttribute("aria-pressed", i === active);
      el.style.setProperty("--progress", i < active ? 1 : 0);
    });
    $("#counter").textContent = String(active + 1).padStart(2, "0");
    $("#shot").textContent = keys[active].getAttribute("aria-label");
    old.after(v);
    const reveal = () => {
      if (v !== reel) return;
      v.classList.add("playing");
      setTimeout(
        () => {
          for (const item of hero.querySelectorAll(".reel")) {
            if (item === v) break;
            item.remove();
          }
        },
        reduced.matches ? 0 : 920,
      );
    };
    const frame = new Image();
    frame.onload = reveal;
    frame.src = v.poster;
    v.onplaying = reveal;
    v.onerror = () => {
      if (v === reel) {
        automatic = false;
        paint();
        toggle.hidden = true;
      }
    };
    toggle.hidden = false;
    v.onended = () => {
      if (v === reel && automatic) select(active + 1);
    };
    v.ontimeupdate = () => {
      if (v !== reel || !v.duration) return;
      keys[active].style.setProperty("--progress", v.currentTime / v.duration);
      if (runnable() && v.duration - v.currentTime < 1.8 && !queued) {
        const index = (active + 1) % keys.length;
        queued = { index, video: stage(index, "auto") };
      }
    };
    sync();
  }
  keys.forEach((btn, i) => (btn.onclick = () => select(i)));
  $(".next").onclick = () => select(active + 1);
  $(".prev").onclick = () => select(active - 1);
  toggle.onclick = () => {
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
  portrait.onchange = () => {
    queued = null;
    if (reel.hasAttribute("src")) select(active);
  };
  new IntersectionObserver(([entry]) => {
    visible = entry.isIntersecting;
    sync();
  }).observe(hero);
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
