import { reels as scenes } from "./reels.mjs";
import { showcase } from "./structures.mjs";
const paths = {
  system:
    '<circle cx="12" cy="12" r="9"/><path fill="currentColor" stroke="none" d="M12 3a9 9 0 0 0 0 18Z"/>',
  light:
    '<circle cx="12" cy="12" r="4"/><path d="M12 2v2m0 16v2M2 12h2m16 0h2M4.93 4.93l1.42 1.42m11.3 11.3 1.42 1.42M19.07 4.93l-1.42 1.42m-11.3 11.3-1.42 1.42"/>',
  dark: '<path d="M20.8 14A9 9 0 0 1 10 3.2 9 9 0 1 0 20.8 14Z"/>',
  check: '<path d="m5 12 4.5 4.5L19 7"/>',
  download: '<path d="M12 3v12m-5-5 5 5 5-5M4 15v5h16v-5"/>',
  world:
    '<circle cx="12" cy="12" r="9"/><ellipse cx="12" cy="12" rx="4" ry="9"/><path d="M3 12h18"/>',
  play: '<path fill="currentColor" stroke="none" d="M6 4.4q0-1.6 1.5-.8L20 11.1q1.4.9 0 1.8L7.5 20.4q-1.5.8-1.5-.8z"/>',
  pause:
    '<path fill="currentColor" stroke="none" d="M6 4h4v16H6zm8 0h4v16h-4z"/>',
  left: '<path d="m15 5-7 7 7 7"/>',
  right: '<path d="m9 5 7 7-7 7"/>',
  down: '<path d="M12 2v19m-6-6 6 6 6-6"/>',
  close: '<path d="m5 5 14 14M19 5 5 19"/>',
  out: '<path d="M5 19 19 5M6 5h13v13"/>',
  full: '<path d="M4 10V4h6m4 0h6v6m0 4v6h-6m-4 0H4v-6"/>',
  shrink: '<path d="M10 4v6H4m16 0h-6V4m0 16v-6h6M4 14h6v6"/>',
  sound: '<path d="M3 9h4l5-5v16l-5-5H3zM16 8q4 4 0 8m3-11q7 7 0 14"/>',
  mute: '<path d="M3 9h4l5-5v16l-5-5H3zM16 9l6 6m0-6-6 6"/>',
  menu: '<path d="M2 8h20M2 16h20"/>',
};
export const icon = (name) =>
  `<svg class="ico i-${name}" aria-hidden="true" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.65" stroke-linecap="round" stroke-linejoin="round">${paths[name]}</svg>`;

// Custom geometric wordmark. The angular terminals echo the cuts in the V emblem.
export const lettering = `<svg aria-hidden="true" viewBox="0 0 503 101" fill="currentColor" fill-rule="evenodd">
<path d="M0 4H22L48 76L74 4H95L59 99H36Z"/>
<path d="M116 26a37.5 37.5 0 1 0 0 75a37.5 37.5 0 1 0 0-75Zm0 17a18.5 20.5 0 1 0 0 41a18.5 20.5 0 1 0 0-41Z"/>
<path d="M149 28h22l15 22 15-22h21l-25 34 26 37h-22l-16-24-16 24h-22l27-37z"/>
<path d="M315 34h-22c-4-9-12-14-24-14-18 0-29 13-29 32 0 18 11 31 29 31 15 0 24-7 26-19h-29V47h50v9c0 26-19 45-48 45-29 0-49-21-49-49s21-50 50-50c24 0 41 12 46 32Z"/>
<path d="M324 3h19v96h-19zm31 25h19v71h-19zM355 1h19v17h-19zM386 28h18v9c6-7 13-11 23-11 17 0 26 11 26 29v44h-19V58c0-10-5-15-13-15-10 0-16 7-16 18v38h-19Z" transform="translate(-1 0)"/>
<path d="M467 10h19v18h16v16h-16v30c0 7 3 9 10 9h6v16h-12c-16 0-23-7-23-22V44h-10V28h10Z"/></svg>`;
export function cinema({
  t,
  root,
  release,
  compare,
  img,
  diagram,
  arrow,
  action,
}) {
  const reels = scenes.map(([key, en, cn, enShort, cnShort]) => [
    key,
    t(en, cn),
    t(enShort, cnShort),
  ]);
  const chapters = [
    [
      "beneath",
      "WATER",
      t("Below the falls", "瀑布之下"),
      t(
        "Dive through the foam. Under the surface, bubbles trace the current back to the light.",
        "潜入水潭，瀑布在头顶碎成白沫。顺着气泡往上看，水面映出脚下的河床。",
      ),
    ],
    [
      "cove",
      "LIGHT",
      t("Autumn light", "秋色入水"),
      t(
        "The blue of the river deepens in the shadow of the cliff. Where sunlight reaches the sand, it turns turquoise.",
        "山崖下的水是深蓝色的。阳光穿过浅滩，沙地上的一小片水忽然亮成了青绿。",
      ),
    ],
    [
      "sand",
      "SKY",
      t("Above the cliffs", "山崖之上"),
      t(
        "Clouds gather over the peaks. Along the cliffs, the last light catches the red leaves.",
        "云层掠过山顶，最后一束光还留在崖边的红叶上。",
      ),
    ],
    [
      "ridge",
      "DISTANCE",
      t("Above the pines", "越过林海"),
      t(
        "From the river, the canopy looks like a wall. Rise above it and each ridge takes shape.",
        "从河面看过去，云杉密得像一堵墙。升到树梢上方，远处的山脊才显出轮廓。",
      ),
    ],
    [
      "falls",
      "MATERIALS",
      t("On the bank", "水边的石头"),
      t(
        "Look beside the falls. Rough stone catches the sun, while its submerged edges shimmer with the current.",
        "沿瀑布两侧看下去。水面上是日光照亮的粗糙石纹，水面下的棱角随着波纹轻轻摇晃。",
      ),
    ],
  ];
  return `<section class="hero" id="top" aria-labelledby="hero-title" data-assets="${root}assets/cinema/">
 <picture class="poster"><source type="image/avif" media="(orientation:portrait)" srcset="${root}assets/cinema/${reels[0][0]}-tall.avif"><source media="(orientation:portrait)" srcset="${root}assets/cinema/${reels[0][0]}-tall.webp"><source type="image/avif" srcset="${root}assets/cinema/${reels[0][0]}-wide.avif"><img alt="" fetchpriority="high" src="${root}assets/cinema/${reels[0][0]}-wide.webp"></picture>
 <video class="reel" aria-hidden="true" muted playsinline preload="none"></video>
 <div class="hero-copy">
 <h1 id="hero-title"><span class="sr">VoxGlint</span>${lettering}</h1>
 <p>${t("Minecraft Java Edition, rendered in Unreal Engine", "用虚幻引擎实时渲染 Minecraft Java 版")}</p>
 <div class="hero-actions"><a class="button" href="download.html">${icon("download")}${t("Download", "下载")} ${release.tag_name}</a>
 <a class="watch" data-mobile-src="${root}assets/cinema/voxglint-film-mobile.mp4" href="${root}assets/cinema/voxglint-film.mp4"><span>${icon("play")}</span>${t("Watch film", "观看短片")}</a></div>
 </div>
 <div class="transport">
 <div class="timeline"><button class="playback" aria-label="${t("Pause scenes", "暂停场景播放")}">${icon("pause")}${icon("play")}</button>
 <output id="counter">01</output><div class="tracks">${reels.map(([key, label, short], i) => `<button data-scene="${key}" data-short="${short}" aria-label="${label}" aria-pressed="${!i}"><span></span></button>`).join("")}</div><span>0${reels.length}</span></div>
 <a href="#difference" class="continue" aria-label="${t("Compare renders", "查看画面对比")}">${icon("down")}</a>
 <div class="switch"><span id="shot" aria-live="off">${reels[0][1]}</span><button class="round prev" aria-label="${t("Previous scene", "上一场景")}">${icon("left")}</button><button class="round next" aria-label="${t("Next scene", "下一场景")}">${icon("right")}</button></div></div>
 </section>
 <dialog class="film" aria-label="${t("VoxGlint short film", "VoxGlint 实机短片")}"><button class="round" aria-label="${t("Close film", "关闭短片")}">${icon("close")}</button><div class="screen"><video playsinline preload="none" aria-label="${t("VoxGlint · Music only", "VoxGlint 实机短片 · 纯音乐")}"></video>
 <span class="film-loading" role="status" hidden>${t("Buffering…", "缓冲中…")}</span>
 <div class="screen-tools">
 <button class="run-film" aria-label="${t("Play", "播放")}">${icon("play")}${icon("pause")}</button>
 <span class="runtime">0:00</span>
 <input type="range" id="seek" aria-label="${t("Film position", "短片进度")}" min="0" max="48" step="0.1" value="0">
 <span class="length">0:48</span>
 <button class="film-quality" type="button">${t("Full HD", "原画")}</button>
 <button class="volume" aria-label="${t("Mute", "静音")}">${icon("sound")}${icon("mute")}</button>
 <button class="fullscreen" aria-label="${t("Full screen", "全屏")}">${icon("full")}${icon("shrink")}</button></div></div>
 <a class="film-error" hidden href="${root}assets/cinema/voxglint-film.mp4" download>${t("Playback failed. Download the film", "播放失败，下载短片")}</a><div class="credits"><span>VoxGlint &nbsp; / &nbsp; 0.33.0</span><span>LiisMoor · Emerge (Afterlight Mix)</span></div></dialog>
 <section id="difference" class="wide shell"><div class="section-head"><div><p class="eyebrow">01 &nbsp; / &nbsp; VANILLA &amp; VOXGLINT</p><h2>${t("One bay, two renderers", "同一片河湾，两种渲染")}</h2></div><p>${t("Drag to compare vanilla Minecraft 26.4.1 and VoxGlint from the same viewpoint. Watch the treetops reflected in the water.", '<span class="term">拖动分界线，</span>对比原版 <span class="term">Minecraft 26.4.1</span> 和 VoxGlint。<span class="term">机位相同，</span>留意树冠在水中的倒影。')}</p></div>${compare(true)}<a class="visual-note text-link" href="gallery.html#west-bay">${t("Compare morning and daylight", "再看清晨与日间的变化")} ${icon("out")}</a></section>
 <section class="exhibit" id="gallery" aria-label="${t("Rendering features", "画面特性")}">
 ${chapters.map(([id, k, title, copy], i) => `<article id="view-${id}" ${i ? "hidden" : ""}>${img(id, "(max-width: 760px) 930px, 100vw")}<div class="exhibit-copy"><p class="eyebrow">02 &nbsp; / &nbsp; ${k}</p><h2>${title}</h2><p>${copy}</p>${arrow("gallery.html?view=" + ["water", "light", "sky", "sky", "light"][i] + "#collection", t("Explore the gallery", "浏览实机画廊"))}</div></article>`).join("")}
 <div class="scene-tabs">${[t("Water", "水体"), t("Light", "光照"), t("Sky", "天空"), t("Distance", "远景"), t("Materials", "材质")].map((name, i) => `<button aria-pressed="${!i}" aria-controls="view-${chapters[i][0]}">${name}</button>`).join("")}</div></section>
 <section class="engine shell" id="architecture"><p class="eyebrow">03 &nbsp; / &nbsp; THE ENGINE</p><h2>${t("From block to pixel", "从方块到像素")}</h2><p>${t("Place a torch by the river. VoxGlint sends the change through Fabric to Unreal Engine, and the riverbank lights up. Minecraft still draws your inventory, chat and menus.", "在河岸插下一支火把，VoxGlint 通过 Fabric 把变化同步给虚幻引擎，火光随即映亮岸边的方块。背包、聊天和菜单仍由 Minecraft 绘制。")}</p>${diagram}${arrow("technology.html#bridge", t("How the bridge works", "了解渲染架构"))}${showcase(t, root, icon)}</section>${action}`;
}
