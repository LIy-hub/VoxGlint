import { photos, originals, widths } from "./photos.mjs";
import { repo } from "./github.js";
import { guide } from "./guide.mjs";
export function pages(zh, release) {
  const t = (en, cn) => (zh ? cn : en);
  const root = zh ? "../" : "./";
  const title = {
    index: t("Light shapes the world.", "光，塑造世界。"),
    technology: t("Technology", "技术"),
    gallery: t("Gallery", "画廊"),
    docs: t("Docs", "文档"),
    download: t("Download", "下载"),
  };
  const text = t(
    "VoxGlint brings Unreal Engine lighting, water and skies to Minecraft Java Edition.",
    "VoxGlint 用虚幻引擎重新绘制 Minecraft Java 版的光影、水面与天空。",
  );
  const arrow = (url, label) =>
    `<a class="text-link" href="${url}">${label} <span aria-hidden="true">→</span></a>`;
  const link = (id, body = title[id]) => `<a href="${id}.html">${body}</a>`;
  const asset = (id, w) => root + "assets/" + id + "-" + w + ".webp";
  const photo = (id) => originals.find((p) => p[0] === id);
  function img(id, sizes, cls = "", priority = false) {
    const [, source, , , , alt, cn] = photo(id);
    const set = widths(source);
    const w = set.at(-1);
    return `<img class="${cls}" src="${asset(id, 1120)}" srcset="${set.map((n) => asset(id, n) + " " + n + "w").join(", ")}" sizes="${sizes}" width="${w}" height="${w === 2560 ? 1369 : (w * 9) / 16}" alt="${t(alt, cn) || t("West Bay in vanilla Minecraft.", "原版 Minecraft 中的西湾。")}" ${priority ? 'fetchpriority="high"' : 'loading="lazy" decoding="async"'}>`;
  }
  function compare(home = false) {
    const sizes = home
      ? "(max-width: 760px) 100vw, (max-width: 2000px) 75vw, 1422px"
      : "(max-width: 1900px) 95vw, 1800px";
    return `<div class="compare" id="compare">
  <div class="plates">${img("bay", sizes, "scene scene-after", home)}${img("vanilla", sizes, "scene scene-before", home)}
  </div>
  <span class="label before-label">${t("Vanilla", "原版")}</span><span class="label after-label">VoxGlint</span>
  <div class="divider" aria-hidden="true"><span class="handle"><svg viewBox="0 0 24 24" width="23" height="23" fill="none" stroke="currentColor" stroke-width="1.45"><path d="m9 6-6 6 6 6m6-12 6 6-6 6" stroke-linecap="round" stroke-linejoin="round"/></svg></span></div>
  <input id="compare-range" aria-label="${t("Compare vanilla Minecraft and VoxGlint at West Bay", "拖动对比西湾的原版与 VoxGlint 画面")}" type="range" min="0" max="100" value="${home ? 40 : 50}">
  ${home ? `<a class="visual-note" href="gallery.html#west-bay">${t("West Bay  /  Full comparison", "西湾  /  全幅对比")} ↗</a>` : ""}
  </div>`;
  }
  function card(id, strip = false, priority = false) {
    const [, source, subjects, en, cn, alt, cnAlt] = photo(id);
    const w = widths(source).at(-1),
      dim = w + " × " + (w === 2560 ? 1369 : (w * 9) / 16);
    const name = t(en, cn);
    return `<a class="gallery-card" data-gallery-category="${subjects}" href="${asset(id, w)}" data-gallery-src="${asset(id, w)}" data-gallery-caption="${name}   /   ${dim}" data-gallery-alt="${t(alt, cnAlt)}">
  ${img(id, strip ? "(max-width:760px) 34vw, 21vw" : "(max-width: 760px) 95vw, (max-width:1900px) 47vw, 880px", "", priority)}
  <span>${name}${strip ? "" : `<small>${dim}　↗</small>`}</span></a>`;
  }
  const dialog = `<dialog id="gallery-dialog" aria-labelledby="gallery-caption"><div class="dialog-controls"><span id="number"></span><button type="button" id="gallery-prev">← ${t("Prev", "上一张")}</button><button type="button" id="gallery-next">${t("Next", "下一张")} →</button><button type="button" data-close-dialog class="close-dialog">${t("Close", "关闭")}</button></div><img id="gallery-preview" alt=""><p id="gallery-caption" aria-live="polite"></p><a id="open-frame" target="_blank" rel="noopener">${t("Open full size", "查看大图")} ↗</a></dialog>`;
  const diagram = `<div class="engine-diagram">${[
    ["GAME", "Minecraft", t("World state and gameplay", "世界状态与游戏逻辑")],
    ["BRIDGE", "Fabric", t("Scene synchronization", "场景同步")],
    [
      "RENDERER",
      "Unreal Engine",
      t("Lighting and presentation", "光照与最终画面"),
    ],
  ]
    .map(
      ([key, label, desc]) =>
        `<div><span class="diagram-label">${key}</span><strong>${label}</strong><small>${desc}</small></div>`,
    )
    .join('<span class="diagram-connector"></span>')}</div>`;
  const action = `<section class="cta shell"><h2>${t("See it in your world.", "在你的世界里试试。")}</h2><div><a class="button" href="download.html">${title.download}</a>${arrow("docs.html", t("Installation guide", "安装指南"))}</div></section>`;
  const intro = (k, h, p, extra = "") =>
    `<header class="intro shell"><div><p class="eyebrow">${k}</p><h1>${h}</h1></div><div><p>${p}</p>${extra}</div></header>`;
  const home = `<section class="hero shell" id="top" aria-labelledby="hero-title">
 <div class="hero-copy"><p class="eyebrow">REAL-TIME RENDERING / MINECRAFT</p>
 <h1 id="hero-title">${t("Light shapes<br>the world.", "光，塑造<br>世界。")}</h1>
 <p class="hero-description">${t("A real-time renderer for Minecraft Java Edition, powered by Unreal Engine.", "为 Minecraft Java 版打造的实时渲染器，基于虚幻引擎。")}</p>
 <div class="hero-actions"><a class="button" href="download.html">${title.download}</a>${arrow("technology.html", t("Explore the technology", "探索技术"))}</div></div>
 <div class="hero-visual">${compare(true)}</div></section>
 <section class="pipeline shell" id="gallery"><div class="pipeline-copy"><h2>${t("The craft of light.", "方块里的光。")}</h2><p>${t("Candlelight, lava and a portal in the dark.", "烛火、熔岩，和暗处的传送门。")}</p>${arrow("gallery.html", t("View the gallery", "浏览实机画廊"))}</div>
 <div class="triptych">${["vault", "portal", "depths"].map((id) => card(id, true)).join("")}</div></section>
 <section class="engine shell" id="architecture"><div class="section-marker">THE ENGINE</div><div class="engine-description"><h2>${t("A familiar world.<br>A different renderer.", "熟悉的世界，<br>全新的渲染方式。")}</h2><p>${t("Minecraft runs the game. A Fabric mod passes the scene to Unreal Engine, which draws everything from distant terrain to the tool in your hand. Your inventory, chat and menus stay in Minecraft.", "Minecraft 负责游戏逻辑。Fabric 模组将场景交给虚幻引擎，绘制远处的地形和手中的工具。背包、聊天和菜单依然由 Minecraft 绘制。")}</p>${arrow("technology.html#bridge", t("Explore the architecture", "了解桥接架构"))}</div>${diagram}</section>${action}${dialog}`;
  const filters = {
    all: t("All", "全部"),
    light: t("Lighting", "光影"),
    water: t("Water", "水体"),
    sky: t("Horizons", "远景"),
    nether: t("Nether", "下界"),
  };
  const gallery = `${intro("IN GAME / 01 — 12", t("In the world.", "置身其中。"), t("Twelve in-game captures. Select a frame to see it at its original dimensions.", "十二张实机截图。点开画面，可左右滑动浏览，或按原始尺寸查看。"), arrow("#west-bay", t("Compare West Bay", "对比西湾画面")))}
 <section class="gallery shell" aria-label="${title.gallery}"><div class="gallery-controls" role="group" aria-label="${t("Filter screenshots", "筛选截图")}">${Object.entries(
   filters,
 )
   .map(
     ([id, label]) =>
       `<button type="button" data-gallery-filter="${id}" aria-pressed="${id === "all"}">${label}</button>`,
   )
   .join("")}</div>
 <div class="gallery-grid">${photos.map(([id], i) => card(id, false, i < 2)).join("")}</div></section>
 <section class="wide shell" id="west-bay"><div class="section-head"><div><p class="eyebrow">VANILLA / VOXGLINT</p><h2>${t("West Bay.", "西湾。")}</h2></div><p>${t("Drag the divider or use the arrow keys. Both captures use the same viewpoint. Sky and lighting differ between renders.", "拖动分隔线或按方向键对比。两张截图机位相同，天空与光照表现不同。")}</p></div>${compare()}</section>${action}${dialog}`;
  const techRows = [
    [
      "bridge",
      "FABRIC",
      t("One block changes.", "放下一块方块。"),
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
      t("Where the light lands.", "光落在何处。"),
      t(
        "In v0.32.0, software Lumen is the default. The optional voxel DDA path steps through the block grid and tests nearby shapes such as fences and stairs for indirect light and reflections.",
        "v0.32.0 默认使用软件 Lumen。可选的体素 DDA 沿方块网格逐格追踪，计算间接光与反射时会检测附近楼梯、栅栏等方块的实际形状。",
      ),
      t(
        "Hardware ray tracing depends on your GPU and driver. High Raster uses virtual shadow maps and screen-space reflections, so objects outside the view can disappear from reflections.",
        "硬件光追取决于显卡与驱动。纯光栅高使用虚拟阴影贴图和屏幕空间反射，移出屏幕的物体可能从倒影中消失。",
      ),
      "portal",
    ],
    [
      "water",
      "WATER &amp; WEATHER",
      t("Above and below water.", "水面上下。"),
      t(
        "Water follows the surface of the blocks in the world. Beneath it, absorption and scattering change how far you can see. Above it, boats disturb reflections as they pass.",
        "水面沿用世界中的方块几何。水下，光的吸收和散射改变了视野的深度。水面上，木船驶过时的涟漪打散了倒影。",
      ),
      t(
        "Adjust clarity, caustics and shafts of sunlight separately. Weather controls cover volumetric clouds, fog and the reflections left on wet ground.",
        "可以分别调节清澈度、焦散和水下光柱。天气设置还能控制体积云、雾与雨后积水的反光。",
      ),
      "colonnade",
    ],
    [
      "performance",
      "IMAGE &amp; PERFORMANCE",
      t("A frame in motion.", "运动中的画面。"),
      t(
        "TSR reconstructs the image from successive frames. Compatible systems can switch to DLSS, FSR or XeSS. If a selected upscaler is unavailable, the renderer uses TSR.",
        "TSR 利用连续帧重建画面。兼容设备可切换至 DLSS、FSR 或 XeSS。设备不支持所选超分算法时，渲染器回退至 TSR。",
      ),
      t(
        "Watch the internal resolution and UE frame rate in settings. Try the same route through your world after changing just one setting. Reflections, volumetric clouds and distant terrain are useful places to start.",
        "在设置中查看内部渲染分辨率与 UE 帧率。每次只改一项，沿相同路线复测。可以先试反射、体积云和远景距离。",
      ),
      "island",
    ],
  ];
  const technology = `${intro("THE ENGINE / 01 — 04", t("The craft of light.", "光影背后。"), text, arrow("docs.html#settings", t("Choose a rendering mode", "选择渲染模式")))}
 <div class="tech shell">${techRows.map(([id, k, h, p, q, pic], i) => `<section class="chapter" id="${id}"><div class="chapter-copy"><p class="eyebrow">0${i + 1}　/　${k}</p><h2>${h}</h2><p>${p}</p><p>${q}</p></div>${pic ? img(pic, "(max-width:760px) 94vw, 50vw") : diagram}</section>`).join("")}</div>${action}`;
  const { docs, download } = guide({ t, intro, release, arrow, img });
  const legal = `<section class="wide shell" id="legal" aria-labelledby="legal-title"><div class="section-head"><div><p class="eyebrow">${t("PROJECT STATUS", "项目性质")}</p><h2 id="legal-title">${t("Legal notice.", "法律声明。")}</h2></div><p><strong>${t("VoxGlint is not an official Minecraft product and is not approved by or associated with Mojang or Microsoft.", "VoxGlint 并非 Minecraft 官方产品，未经 Mojang 或 Microsoft 批准，且与两者均无关联。")}</strong></p></div><p>${t("VoxGlint is independently maintained. Minecraft and related assets belong to their respective rightsholders.", "VoxGlint 由独立开发者维护。Minecraft 及相关资产归各自权利人所有。")}</p></section>`;
  const labels = {
    index: home,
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
    const brand = `<a class="brand" href="index.html" aria-label="${t("VoxGlint home", "VoxGlint 首页")}"><span class="brand-mark"><img src="${root}assets/voxglint.svg" alt=""></span>VoxGlint</a>`;
    const pageTitle =
      key === "index"
        ? "VoxGlint — " + title.index
        : title[key] + " — VoxGlint";
    const description = {
      index: text,
      technology: t(
        "How the Fabric bridge, Lumen, voxel lighting and water work in VoxGlint.",
        "详解 VoxGlint 的 Fabric 桥接、Lumen、体素光照和水体。",
      ),
      gallery: t(
        "Explore VoxGlint screenshots and compare West Bay with vanilla Minecraft.",
        "浏览 VoxGlint 实机截图，对比西湾的原版与渲染器画面。",
      ),
      docs: t(
        "Install VoxGlint, select a Fabric mod and troubleshoot rendering issues.",
        "安装 VoxGlint，选择匹配的 Fabric 模组并排查渲染故障。",
      ),
      download: t(
        "Download VoxGlint releases and verify checksums from GitHub.",
        "从 GitHub 下载 VoxGlint 发布包并核对校验值。",
      ),
    };
    const nav = (id) =>
      `<a href="${id}.html" ${id === key ? 'aria-current="page"' : ""} ${id === "download" ? 'class="button compact"' : ""}>${title[id]}</a>`;
    return [
      key,
      `<!doctype html><html lang="${t("en", "zh-CN")}" class="no-js"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><meta name="theme-color" content="#1d1a16"><meta name="description" content="${description[key]}"><title>${pageTitle}</title><link rel="alternate" hreflang="${t("zh-CN", "en")}" href="${other}${key}.html"><link rel="canonical" href="${canonical}"><meta property="og:title" content="${pageTitle}"><meta property="og:description" content="${description[key]}"><meta property="og:type" content="website"><meta property="og:url" content="${canonical}"><meta property="og:image" content="https://liy-hub.github.io/VoxGlint/assets/bay-1120.webp"><link rel="icon" type="image/png" sizes="48x48" href="${root}assets/voxglint-48.png"><link rel="icon" type="image/svg+xml" href="${root}assets/voxglint.svg"><link rel="apple-touch-icon" href="${root}assets/voxglint-180.png"><link rel="stylesheet" href="${root}styles.css"><script defer src="${root}interactions.js"></script></head><body>
 <a class="skip" href="#main">${t("Skip to content", "跳至正文")}</a><header class="header shell">${brand}<button class="mobile-menu" id="menu-toggle" type="button" aria-expanded="false">${t("Menu", "菜单")}</button><nav id="nav-links" aria-label="${t("Main navigation", "主导航")}">${nav("technology")}${nav("gallery")}${nav("docs")}<a href="${repo}" target="_blank" rel="noopener">GitHub ↗</a><a class="language" href="${other}${key}.html" lang="${t("zh-CN", "en")}">${t("中文", "EN")}</a>${nav("download")}</nav></header>
 <main id="main">${content}</main><footer class="footer shell">${brand}<span>${t("Independent renderer project · Unofficial Minecraft project", "独立渲染器项目 · 非 Minecraft 官方项目")}</span><div>${link("docs")}<a href="docs.html#legal">${t("Legal", "法律声明")}</a><a href="${repo}/issues">${t("Issues", "反馈问题")} ↗</a></div></footer></body></html>`,
    ];
  });
}
