import { appearance, restoreTheme } from "./appearance.mjs";
import { cinema, icon, lettering } from "./cinema.mjs";
import { bridge } from "./bridge.mjs";
import { photos, originals, widths, heightOf } from "./photos.mjs";
import { repo } from "./github.js";
import { guide } from "./guide.mjs";
export function pages(zh, release) {
  const t = (en, cn) => (zh ? cn : en);
  const root = zh ? "../" : "./";
  const title = {
    index: t("Overview", "概览"),
    technology: t("Technology", "技术"),
    gallery: t("Gallery", "画廊"),
    docs: t("Docs", "文档"),
    download: t("Download", "下载"),
  };
  const text = t(
    "VoxGlint uses Unreal Engine to render flowing water, regional weather and lighting in Minecraft Java Edition.",
    "VoxGlint 用虚幻引擎绘制 Minecraft Java 版的水流、区域天气和光影。",
  );
  const arrow = (url, label) =>
    `<a class="text-link" href="${url}">${label} <span aria-hidden="true">→</span></a>`;
  const link = (id, body = title[id]) => `<a href="${id}.html">${body}</a>`;
  const asset = (id, w) =>
    root +
    "assets/" +
    (["falls", "beneath"].includes(id) ? "" : "cinema/") +
    id +
    "-" +
    w +
    ".webp";
  const photo = (id) => originals.find((p) => p[0] === id);
  function img(id, sizes, cls = "", priority = false) {
    const [, source, , , , alt, cn] = photo(id);
    const set = widths(source);
    const w = set.at(-1);
    return `<img class="${cls}" src="${asset(id, 1120)}" srcset="${set.map((n) => asset(id, n) + " " + n + "w").join(", ")}" sizes="${sizes}" width="${w}" height="${heightOf(source)}" alt="${t(alt, cn)}" ${priority ? 'fetchpriority="high"' : 'loading="lazy" decoding="async"'}>`;
  }
  function compare(vanilla = false) {
    const sizes = "(max-width:1600px) 90vw, 1500px";
    return `<div class="compare" id="compare">
  <div class="plates">${img(vanilla ? "day" : "river-first", sizes, "scene scene-after")}${img(vanilla ? "vanilla033" : "river-noon", sizes, "scene scene-before")}
  </div>
  <span class="label before-label">${vanilla ? t("Vanilla", "原版") : t("Daylight", "日间")}</span><span class="label after-label">${vanilla ? "VoxGlint" : t("Dawn", "清晨")}</span>
  <div class="divider" aria-hidden="true"><span class="handle"><svg viewBox="0 0 24 24" width="23" height="23" fill="none" stroke="currentColor" stroke-width="1.45"><path d="m9 6-6 6 6 6m6-12 6 6-6 6" stroke-linecap="round" stroke-linejoin="round"/></svg></span></div>
  <input id="compare-range" aria-label="${vanilla ? t("Compare vanilla Minecraft and VoxGlint from the same viewpoint", "拖动对比同一机位的原版与 VoxGlint") : t("Compare daylight and dawn at the same viewpoint", "拖动对比同一机位的日间与清晨")}" type="range" min="0" max="100" value="50">

  </div>`;
  }
  function card(id, index) {
    const panorama = (index + 1) % 5 === 0;
    const sizes = panorama
      ? "(max-width: 760px) 95vw, (max-width:1744px) 86vw, 1500px"
      : "(max-width: 760px) 95vw, (max-width:1900px) 47vw, 880px";
    const [, source, subjects, en, cn, alt, cnAlt] = photo(id);
    const w = widths(source).at(-1),
      dim = w + " × " + heightOf(source);
    const name = t(en, cn);
    return `<a class="gallery-card" id="photo-${id}" data-gallery-category="${subjects}" href="${asset(id, w)}" data-gallery-src="${asset(id, w)}" data-gallery-caption="${name}   /   ${dim}" data-gallery-alt="${t(alt, cnAlt)}">
  <picture class="gallery-frame">${img(id, sizes, "", index < 2)}</picture>
  <span>${name}<small>${dim}${icon("out")}</small></span></a>`;
  }
  const dialog = `<dialog id="gallery-dialog" aria-labelledby="gallery-caption"><div class="dialog-controls"><span id="number"></span><button type="button" id="gallery-prev">← ${t("Prev", "上一张")}</button><button type="button" id="gallery-next">${t("Next", "下一张")} →</button><button type="button" data-close-dialog class="close-dialog">${t("Close", "关闭")}</button></div><div class="gallery-stage"><img id="gallery-preview" width="2560" height="1440" alt="" decoding="async"></div><p id="gallery-caption" aria-live="polite"></p><a id="open-frame" target="_blank" rel="noopener">${t("Open full size", "查看大图")} ↗</a></dialog>`;
  const diagram = bridge(t);
  const closing = (background = "lake") =>
    `<section class="cta">${img(background, "100vw")}<div><p class="eyebrow">VOXGLINT &nbsp; / &nbsp; ${release.tag_name}</p><h2>${t("Step into your world", "走进你的世界")}</h2><p class="cta-platforms"><a href="download.html#windows">Windows x64</a> · <a href="download.html#macos">macOS ${t("preview", "预览版")}</a></p><div><a href="download.html" class="button">${icon("download")}${t("Get VoxGlint", "下载 VoxGlint")}</a>${arrow("docs.html", t("Installation guide", "安装指南"))}</div></div></section>`;
  const action = closing();
  const intro = (k, h, p, extra = "") =>
    `<header class="intro shell"><div><p class="eyebrow">${k}</p><h1>${h}</h1></div><div><p>${p}</p>${extra}</div></header>`;

  const filters = {
    all: t("All", "全部"),
    light: t("Light", "光影"),
    water: t("Water", "水体"),
    sky: t("Landscapes", "远景"),
    structures: t("Structures", "建筑"),
  };
  const gallery = `${intro("IN GAME &nbsp; / &nbsp; 0.33.0", t("In-game gallery", "实机画廊"), t("Captured in game with hardware ray tracing. Select a frame to view it at full resolution.", "游戏内开启硬件光追拍摄。<span class='gallery-hint'>点开看原图，左右滑动切换。</span>"), arrow("#west-bay", t("Time of day", "对比清晨与日间")))}
 <section id="collection" class="gallery shell" aria-label="${title.gallery}"><div class="gallery-controls" role="group" aria-label="${t("Filter screenshots", "筛选截图")}">${Object.entries(
   filters,
 )
   .map(
     ([id, label]) =>
       `<button type="button" data-gallery-filter="${id}" aria-pressed="${id === "all"}">${label}</button>`,
   )
   .join("")}</div>
 <div class="gallery-grid">${photos.map(([id], i) => card(id, i)).join("")}</div></section>
 <section class="wide shell" id="west-bay"><div class="section-head"><div><p class="eyebrow">DAYLIGHT / DAWN</p><h2>${t("One shore, two moments", "光落在河湾")}</h2></div><p>${t("Move the slider or use the arrow keys. As the sun rises, watch the sand emerge beneath the water.", "拖动分界线，或按方向键。机位不动，太阳升高后，留意左岸浅水下的沙地。")}</p></div>${compare()}</section>${closing("kelp-drift")}${dialog}`;
  const techRows = [
    [
      "bridge",
      "FABRIC",
      t("Place a torch", "插下一支火把"),
      t(
        "Place a torch and Minecraft updates the world. Fabric records the affected 16 × 16 × 16 sections, including face orientation, material and light. Nearby edits get priority while distant sections continue to arrive.",
        "放下火把，Minecraft 更新世界。Fabric 记录受影响的 16 × 16 × 16 区段，包含面朝向、材质和光照。附近的改动优先传输，远处区段继续加载。",
      ),
      t(
        "On Windows, meshes, lights and camera data travel through shared memory. A local connection carries world events and input. Minecraft draws its menus over the Unreal view.",
        "在 Windows 上，网格、光源与相机数据通过共享内存传输。世界事件和输入通过本机连接同步，Minecraft 的菜单叠加在虚幻引擎的画面之上。",
      ),
      null,
    ],
    [
      "lighting",
      "LIGHT &amp; SHADOW",
      t("Surfaces in light", "光照与材质"),
      t(
        "Sunlight through stained glass casts a pattern on the floor. A brick joint catches a thin line of shadow. Built-in PBR maps give 1,229 block textures in Minecraft 26.3 distinct surfaces while keeping their original colors.",
        "阳光透过彩窗，在地板上投出图案。砖缝里留下一道细细的阴影。以 Minecraft 26.3 为基准，内置 PBR 材质保留了 1,229 张方块贴图的原色，让不同表面各有光泽和纹理。",
      ),
      t(
        "Software ray tracing defaults to Lumen. Voxel DDA traces the shapes of nearby stairs, fences and other blocks. Raster High uses screen-space reflections, so objects can disappear from reflections when they leave the frame.",
        "软件光追默认使用 Lumen。选用体素 DDA 时，光线会沿方块网格检测楼梯、栅栏等近处物体的形状。纯光栅高使用屏幕空间反射，移出画面的物体可能从倒影中消失。",
      ),
      "cliffs",
    ],
    [
      "water",
      "WATER &amp; WEATHER",
      t("Above and below water", "水面上下"),
      t(
        "With Natural Water enabled, a stream bends over a ledge and spreads into a curtain. Foam drifts downstream. Dive beneath the falls to see bubbles rise and the riverbed reflected in the surface above.",
        "开启自然水体后，溪水越过崖口，弯成一道水帘，泡沫从落点顺流漂走。潜入瀑布下方，能看见气泡升起。斜向上看，水面还会映出河床。",
      ),
      t(
        "Regional weather blends seven cloud types, from wisps of cirrus to towering storm clouds. In damp valleys you can fly through low clouds. Minecraft still decides where rain and snow fall and where lightning strikes.",
        "从高空丝缕状的卷云到雷雨时高耸的积雨云，区域天气能混合呈现七种云型。在潮湿的山谷里，还能飞进局部低云。雨雪落在哪里、雷电击中何处，仍由 Minecraft 决定。",
      ),
      "beneath",
    ],
    [
      "performance",
      "IMAGE &amp; PERFORMANCE",
      t("A frame in motion", "运动中的画面"),
      t(
        "TSR reconstructs the image from successive frames. Compatible systems can switch to DLSS, FSR or XeSS. If a selected upscaler is unavailable, the renderer uses TSR.",
        "TSR 利用连续帧重建画面。兼容设备可切换至 DLSS、FSR 或 XeSS。设备不支持所选超分算法时，渲染器回退至 TSR。",
      ),
      t(
        "Windows players can switch from SDR to native HDR10 on a compatible display. Calibrate the peak for bright reflections, then adjust the brightness of menus and inventory text independently of the scene.",
        "Windows 版默认使用 SDR。在支持 HDR 的屏幕上可以启用原生 HDR10，按显示器能力设置峰值亮度，为高光保留细节。菜单和物品栏的亮度可以单独调整。",
      ),
      "ridge",
    ],
  ];
  const technology = `${intro("THE ENGINE / 01 — 04", t("Inside the renderer", "渲染原理"), text, arrow("docs.html#settings", t("Choose a rendering mode", "选择渲染模式")))}
 <div class="tech shell">${techRows.map(([id, k, h, p, q, pic], i) => `<section class="chapter" id="${id}"><div class="chapter-copy"><p class="eyebrow">0${i + 1}　/　${k}</p><h2>${h}</h2><p>${p}</p><p>${q}</p></div>${pic ? img(pic, "(max-width:760px) 94vw, 50vw") : diagram}</section>`).join("")}</div>${action}`;
  const { docs, download } = guide({ t, intro, release, arrow, img });
  const legal = `<section class="wide shell" id="legal" aria-labelledby="legal-title"><div class="section-head"><div><p class="eyebrow">${t("PROJECT STATUS", "项目性质")}</p><h2 id="legal-title">${t("Legal notice.", "法律声明。")}</h2></div><p><strong>${t("VoxGlint is not an official Minecraft product and is not approved by or associated with Mojang or Microsoft.", "VoxGlint 并非 Minecraft 官方产品，未经 Mojang 或 Microsoft 批准，且与两者均无关联。")}</strong></p></div><p>${t("VoxGlint is independently maintained. Minecraft and related assets belong to their respective rightsholders.", "VoxGlint 由独立开发者维护。Minecraft 及相关资产归各自权利人所有。")}</p></section>`;
  const labels = {
    index: cinema({ t, root, release, compare, img, diagram, arrow, action }),
    technology,
    gallery,
    docs: docs + legal,
    download,
  };
  return Object.entries(labels).map(([key, content]) => {
    const canonical =
      "https://liy-hub.github.io/VoxGlint/" +
      (zh ? "zh/" : "") +
      (key === "index" ? "" : key + ".html");
    const other = zh ? "../" : "zh/";
    const brand = `<a class="brand" href="index.html" aria-label="${t("VoxGlint home", "VoxGlint 首页")}"><span class="brand-mark"><img src="${root}assets/voxglint.svg" alt=""></span>${lettering}</a>`;
    const pageTitle =
      key === "index"
        ? "VoxGlint — " +
          t(
            "Unreal Engine renderer for Minecraft Java Edition",
            "Minecraft Java 版虚幻引擎实时渲染器",
          )
        : title[key] + " — VoxGlint";
    const description = {
      index: t(
        "A rendering pipeline rebuilt for Minecraft, with built-in PBR materials, hardware ray tracing and dynamic global illumination.",
        "为方块世界重构实时渲染管线。内置 PBR 材质，支持硬件光追与动态全局光照。",
      ),
      technology: t(
        "Explore how VoxGlint renders Minecraft with built-in PBR materials, natural water, regional weather and native HDR on Windows.",
        "了解 VoxGlint 如何为 Minecraft 绘制原版 PBR 材质、自然水体和区域天气，以及 Windows 原生 HDR 的显示效果。",
      ),
      gallery: t(
        "Explore in-game screenshots and compare light at different times of day.",
        "浏览 VoxGlint 实机截图，对比不同时段的光影。",
      ),
      docs: t(
        "Install the Windows x64 bundle or the Apple Silicon preview of VoxGlint and verify the download.",
        "安装 VoxGlint Windows x64 整合包或 Apple 芯片 Mac 预览版并校验下载文件。",
      ),
      download: t(
        "VoxGlint for Windows x64 and the macOS preview for Apple Silicon.",
        "选择 VoxGlint Windows x64 版或 macOS Apple Silicon 预览版。",
      ),
    };
    const nav = (id) =>
      `<a href="${id}.html" ${id === key ? 'aria-current="page"' : ""} ${id === "download" ? 'class="button compact"' : ""}>${id === "download" ? icon("download") : ""}${title[id]}</a>`;
    return [
      key,
      `<!doctype html><html lang="${t("en", "zh-CN")}" class="no-js"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><meta name="color-scheme" content="light dark"><meta name="theme-color" id="night-chrome" content="#08090c" media="(prefers-color-scheme: dark)"><meta name="theme-color" content="#ffffff"><script>${restoreTheme}</script><meta name="description" content="${description[key]}"><title>${pageTitle}</title><link rel="alternate" hreflang="${t("zh-CN", "en")}" href="${other}${key}.html"><link rel="canonical" href="${canonical}"><meta property="og:title" content="${pageTitle}"><meta property="og:description" content="${description[key]}"><meta property="og:type" content="website"><meta property="og:url" content="${canonical}"><meta property="og:image" content="https://liy-hub.github.io/VoxGlint/assets/voxglint-share.png"><meta property="og:image:type" content="image/png"><meta property="og:image:width" content="1200"><meta property="og:image:height" content="630"><meta property="og:image:alt" content="${t("VoxGlint logo over a blue-lit Minecraft hall", "VoxGlint 标志与蓝光映照的 Minecraft 大厅")}"><meta name="twitter:card" content="summary_large_image"><link rel="icon" type="image/png" sizes="48x48" href="${root}assets/voxglint-48.png"><link rel="icon" type="image/svg+xml" href="${root}assets/voxglint.svg"><link rel="apple-touch-icon" href="${root}assets/voxglint-180.png"><link rel="preload" as="font" href="${root}assets/fonts/Geist-Latin.woff2" type="font/woff2" crossorigin><link rel="stylesheet" href="${root}styles.css"><noscript><link rel="stylesheet" href="${root}noscript.css"></noscript>${["technology", "index"].includes(key) ? `<link rel="stylesheet" href="${root}bridge.css">` : ""}${key === "index" ? `<script defer src="${root}cinema.js"></script>` : ""}<script defer src="${root}interactions.js"></script></head><body class="page-${key}">
 <a class="skip" href="#main">${t("Skip to content", "跳至正文")}</a><header class="header">${brand}${appearance(t, icon)}<button class="mobile-menu" id="menu-toggle" type="button" aria-expanded="false" aria-label="${t("Menu", "菜单")}">${icon("menu")}${icon("close")}</button><nav id="nav-links" aria-label="${t("Main navigation", "主导航")}"><div class="nav-center">${nav("index")}${nav("gallery")}${nav("technology")}${nav("docs")}<a href="${repo}" target="_blank" rel="noopener">GitHub ${icon("out")}</a></div><a class="language" href="${other}${key}.html" lang="${t("zh-CN", "en")}">${icon("world")}${t("中文", "EN")}</a>${nav("download")}</nav></header>
 <main id="main">${content}</main><footer class="footer shell">${brand}<span>${t("An independent renderer for Minecraft Java Edition", "为 Minecraft Java 版打造的独立渲染器")}</span><div>${link("docs")}<a href="docs.html#legal">${t("Legal", "法律声明")}</a><a href="${repo}/issues">${t("Issues", "反馈问题")} ↗</a></div></footer></body></html>`,
    ];
  });
}
