// Keep the four architectural studies separate from the hero and gallery.
export const structures = [
  [
    "monument",
    "Ocean Monument",
    "海底神殿",
    "A passage lit by sea lanterns opens between the kelp.",
    "沿着海带林潜下去，海晶灯照亮了入口。",
  ],
  [
    "trials",
    "Trial Chambers",
    "试炼大厅",
    "The lamp’s reflection glides across the polished copper as the camera rounds the steps.",
    "沿着台阶转过拐角，灯影在铜面上滑过。",
  ],
  [
    "ancient",
    "Ancient City",
    "远古城市",
    "Beyond the sculk, added lanterns pick out the edge of the city’s central arch.",
    "巨门下添了灵魂灯笼，微光勾出深板岩纹理。",
  ],
  [
    "village",
    "Village",
    "村庄",
    "Ripples break up the reflection of a wooden roof beside the footbridge.",
    "沿着木栈道缓缓前行，水波揉碎屋檐的倒影。",
  ],
];
export const structureFiles = [
  "monument-preview.webp",
  ...structures.flatMap(([id]) => [
    id + ".webp",
    id + ".mp4",
    id + "-mobile.mp4",
  ]),
];
export function showcase(t, root, icon) {
  const src = root + "assets/structures/";
  return `<figure class="landmarks" id="structures" aria-label="${t("In-game architecture", "实机建筑巡览")}">
 <div class="landmark-frame" id="landmark-view">
 <img class="landmark-underlay" src="${src}monument-preview.webp" width="288" height="162" fetchpriority="low" alt="">
 <div class="landmark-media"><noscript><img src="${src}monument.webp" alt="${t(...structures[0].slice(3))}" decoding="async" loading="lazy" width="1600" height="900"></noscript></div>
 <button class="landmark-toggle" type="button" hidden aria-label="${t("Play scene", "播放镜头")}">${icon("play")}${icon("pause")}</button>
 </div>
 <figcaption>
 <div class="landmark-list" role="group" aria-label="${t("Select a structure", "选择建筑")}">
 ${structures.map(([id, en, cn, description, zh], i) => `<button type="button" aria-controls="landmark-view" aria-pressed="${!i}" data-building="${id}" data-still="${src}${id}.webp" data-movie="${src}${id}.mp4" data-compact="${src}${id}-mobile.mp4" data-caption="${t(description, zh)}">${t(en, cn)}<span aria-hidden="true"></span></button>`).join("")}
 </div>
 <p class="landmark-caption">${t(...structures[0].slice(3))}</p>
 <noscript>${structures.map(([id, en, cn]) => `<a href="${src}${id}.mp4">${t(en, cn)} ${icon("play")}</a>`).join("")}</noscript>
 </figcaption></figure>`;
}
