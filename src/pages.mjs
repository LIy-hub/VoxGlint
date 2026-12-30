import { photos, originals, widths, heightOf } from "./photos.mjs";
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
    "VoxGlint uses Unreal Engine to render flowing water, regional weather and lighting in Minecraft Java Edition.",
    "VoxGlint 用虚幻引擎绘制 Minecraft Java 版的水流、区域天气和光影。",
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
    return `<img class="${cls}" src="${asset(id, 1120)}" srcset="${set.map((n) => asset(id, n) + " " + n + "w").join(", ")}" sizes="${sizes}" width="${w}" height="${heightOf(source)}" alt="${t(alt, cn) || t("West Bay in vanilla Minecraft.", "原版 Minecraft 中的西湾。")}" ${priority ? 'fetchpriority="high"' : 'loading="lazy" decoding="async"'}>`;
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
      dim = w + " × " + heightOf(source);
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
 <div class="hero-copy"><p class="eyebrow">VOXGLINT ${release.tag_name} / MINECRAFT</p>
 <h1 id="hero-title">${t("Light shapes<br>the world.", "光，塑造<br>世界。")}</h1>
 <p class="hero-description">${t("Unreal Engine brings flowing water and shifting skies to Minecraft Java Edition.", "用虚幻引擎为 Minecraft Java 版实时绘制流动的水面和变幻的天空。")}</p>
 <div class="hero-actions"><a class="button" href="download.html">${title.download}</a>${arrow("technology.html", t("Explore the technology", "探索技术"))}</div></div>
 <div class="hero-visual">${compare(true)}</div></section>
 <section class="pipeline shell" id="gallery"><div class="pipeline-copy"><h2>${t("Water and light.", "水与光。")}</h2><p>${t("Sunlight on the falls, blue shadows underwater and the violet glow of a portal.", "瀑布上的日光，水下的蓝影，传送门边的微光。")}</p>${arrow("gallery.html", t("View the gallery", "浏览实机画廊"))}</div>
 <div class="triptych">${["falls", "beneath", "portal"].map((id) => card(id, true)).join("")}</div></section>
 <section class="engine shell" id="architecture"><div class="section-marker">THE ENGINE</div><div class="engine-description"><h2>${t("A familiar world.<br>A different renderer.", "熟悉的世界，<br>全新的渲染方式。")}</h2><p>${t("Minecraft runs the game. A Fabric mod passes the scene to Unreal Engine, which draws everything from distant terrain to the tool in your hand. Your inventory, chat and menus stay in Minecraft.", "Minecraft 负责游戏逻辑。Fabric 模组将场景交给虚幻引擎，绘制远处的地形和手中的工具。背包、聊天和菜单依然由 Minecraft 绘制。")}</p>${arrow("technology.html#bridge", t("Explore the architecture", "了解桥接架构"))}</div>${diagram}</section>${action}${dialog}`;
  const filters = {
    all: t("All", "全部"),
    light: t("Lighting", "光影"),
    water: t("Water", "水体"),
    sky: t("Horizons", "远景"),
    nether: t("Nether", "下界"),
  };
  const gallery = `${intro("IN GAME / 01 — " + photos.length, t("In the world.", "置身其中。"), t("See the waterfall from above and below the surface in 0.33.0. Open any capture at full size.", "前两张是 0.33.0 同一处瀑布的水上与水下视角。点开可左右滑动，或按原始尺寸查看。"), arrow("#west-bay", t("Compare West Bay", "对比西湾画面")))}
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
        "Sunlight through stained glass casts a pattern on the floor. A brick joint catches a thin line of shadow. Built-in PBR maps give 1,229 block textures in Minecraft 26.3 distinct surfaces while keeping their original colors.",
        "阳光透过彩窗，在地板上投出图案。砖缝里留下一道细细的阴影。以 Minecraft 26.3 为基准，内置 PBR 材质保留了 1,229 张方块贴图的原色，让不同表面各有光泽和纹理。",
      ),
      t(
        "Software ray tracing defaults to Lumen. Voxel DDA traces the shapes of nearby stairs, fences and other blocks. Raster High uses screen-space reflections, so objects can disappear from reflections when they leave the frame.",
        "软件光追默认使用 Lumen。选用体素 DDA 时，光线会沿方块网格检测楼梯、栅栏等近处物体的形状。纯光栅高使用屏幕空间反射，移出画面的物体可能从倒影中消失。",
      ),
      "portal",
    ],
    [
      "water",
      "WATER &amp; WEATHER",
      t("Above and below water.", "水面上下。"),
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
      t("A frame in motion.", "运动中的画面。"),
      t(
        "TSR reconstructs the image from successive frames. Compatible systems can switch to DLSS, FSR or XeSS. If a selected upscaler is unavailable, the renderer uses TSR.",
        "TSR 利用连续帧重建画面。兼容设备可切换至 DLSS、FSR 或 XeSS。设备不支持所选超分算法时，渲染器回退至 TSR。",
      ),
      t(
        "Windows players can switch from SDR to native HDR10 on a compatible display. Calibrate the peak for bright reflections, then adjust the brightness of menus and inventory text independently of the scene.",
        "Windows 版默认使用 SDR。在支持 HDR 的屏幕上可以启用原生 HDR10，按显示器能力设置峰值亮度，为高光保留细节。菜单和物品栏的亮度可以单独调整。",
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
        "Explore how VoxGlint renders Minecraft with built-in PBR materials, natural water, regional weather and native HDR on Windows.",
        "了解 VoxGlint 如何为 Minecraft 绘制原版 PBR 材质、自然水体和区域天气，以及 Windows 原生 HDR 的显示效果。",
      ),
      gallery: t(
        "Explore VoxGlint screenshots and compare West Bay with vanilla Minecraft.",
        "浏览 VoxGlint 实机截图，对比西湾的原版与渲染器画面。",
      ),
      docs: t(
        "Install the VoxGlint Windows bundle, choose a Fabric JAR, and set up water, weather, ray tracing and HDR.",
        "安装 VoxGlint Windows 整合包，选择匹配的 Fabric 模组，设置水体、天气、光追和 HDR。",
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
      `<!doctype html><html lang="${t("en", "zh-CN")}" class="no-js"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><meta name="theme-color" content="#1d1a16"><meta name="description" content="${description[key]}"><title>${pageTitle}</title><link rel="alternate" hreflang="${t("zh-CN", "en")}" href="${other}${key}.html"><link rel="canonical" href="${canonical}"><meta property="og:title" content="${pageTitle}"><meta property="og:description" content="${description[key]}"><meta property="og:type" content="website"><meta property="og:url" content="${canonical}"><meta property="og:image" content="https://liy-hub.github.io/VoxGlint/assets/falls-1120.webp"><link rel="icon" type="image/png" sizes="48x48" href="${root}assets/voxglint-48.png"><link rel="icon" type="image/svg+xml" href="${root}assets/voxglint.svg"><link rel="apple-touch-icon" href="${root}assets/voxglint-180.png"><link rel="stylesheet" href="${root}styles.css"><script defer src="${root}interactions.js"></script></head><body>
 <a class="skip" href="#main">${t("Skip to content", "跳至正文")}</a><header class="header shell">${brand}<button class="mobile-menu" id="menu-toggle" type="button" aria-expanded="false">${t("Menu", "菜单")}</button><nav id="nav-links" aria-label="${t("Main navigation", "主导航")}">${nav("technology")}${nav("gallery")}${nav("docs")}<a href="${repo}" target="_blank" rel="noopener">GitHub ↗</a><a class="language" href="${other}${key}.html" lang="${t("zh-CN", "en")}">${t("中文", "EN")}</a>${nav("download")}</nav></header>
 <main id="main">${content}</main><footer class="footer shell">${brand}<span>${t("Independent renderer project · Unofficial Minecraft project", "独立渲染器项目 · 非 Minecraft 官方项目")}</span><div>${link("docs")}<a href="docs.html#legal">${t("Legal", "法律声明")}</a><a href="${repo}/issues">${t("Issues", "反馈问题")} ↗</a></div></footer></body></html>`,
    ];
  });
}
