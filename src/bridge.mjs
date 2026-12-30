/** A single world drawn twice. <use> inherits the colour variables of the lit scene. */
const point = (x, y, z) => [220 + (x - y) * 16, 172 + (x + y) * 8 - z * 18];
const diamond = (x, y, z, w = 1, d = w) =>
  `M${point(x, y, z)}l${16 * w} ${8 * w} -${16 * d} ${8 * d} -${16 * w} -${8 * w}Z`;
const face = (x, y, z, w, h, side) =>
  `M${point(x, y, z)}l${16 * w * side} ${8 * w}v${18 * h}l${-16 * w * side} -${8 * w}Z`;
const path = (color, d) => `<path fill="var(--vb-${color})" d="${d}"/>`;

function landscape() {
  // Rows run down and right. Level 2 is the waterline.
  const map = [
    "3222455554",
    "3222455554",
    "3322245554",
    "3322244444",
    "3322233443",
    "3332223343",
    "3333222333",
    "3333222233",
    "3333322223",
    "3333322223",
  ];
  // Painter's order keeps distant cliffs behind the near banks.
  const layers = Array.from({ length: 19 }, () => new Map());

  const height = (x, y) => Number(map[x]?.[y] || 0);
  for (let x = 0; x < 10; x++) {
    for (let y = 0; y < 10; y++) {
      const z = height(x, y);
      const facets = layers[x + y];
      const paint = (color, d) =>
        facets.set(color, (facets.get(color) || "") + d);
      const seed = (x * 7 + y * 3 + x * y * 11) % 17;
      const light =
        10 - y + (seed % 4) - (x > 5 && y < 5 ? 4 : 0) + (x < 3 ? 2 : 0);
      const grass =
        light > 9 ? "gold" : light > 6 ? "sun" : light > 3 ? "grass" : "shade";
      const water = y < 4 ? "reflection" : seed % 3 ? "wave" : "water";
      paint(z === 2 ? water : grass, diamond(x, y, z));
      for (const side of [-1, 1]) {
        const neighbor = side === 1 ? height(x, y + 1) : height(x + 1, y);
        const color = side === 1 ? "dark" : "rock";
        for (let level = z; level > neighbor; level--) {
          const edge =
            z === 2
              ? "foam"
              : level === 1 || (level < z && seed % 3)
                ? "base"
                : color;
          const u = x + Number(side === -1),
            v = y + Number(side === 1);
          paint(edge, face(u, v, level, 1, 1, side));
          if (level === z && z > 2)
            paint(
              side === 1 ? "moss" : "leaf",
              face(u, v, level, 1, 0.25, side),
            );
        }
      }
    }
  }
  // Group tiles by pigment within each diagonal and draw the grass caps last.
  const floor = layers
    .map((facets, i) => {
      for (const cap of ["leaf", "moss"]) {
        const d = facets.get(cap);
        if (!d) continue;
        facets.delete(cap);
        facets.set(cap, d);
      }
      const tiles = [...facets].map(([color, d]) => path(color, d)).join("");
      return (
        (i % 4 === 0 ? "<g>" : "") +
        tiles +
        (i % 4 === 3 || i === layers.length - 1 ? "</g>" : "")
      );
    })
    .join("");
  const block = (x, y, z, w, h, top, left, right) =>
    path(left, face(x, y + w, z, w, h, 1)) +
    path(right, face(x + w, y, z, w, h, -1)) +
    path(top, diamond(x, y, z, w));
  const pine = (x, y, z, s) => {
    const tier = (level, w, h, top, left, right) =>
      block(
        x - (w * s) / 2,
        y - (w * s) / 2,
        z + level * s,
        w * s,
        h * s,
        top,
        left,
        right,
      );
    return (
      tier(3, 1, 3, "dark", "base", "bark") +
      tier(3, 3, 1.5, "leaf", "pine", "moss") +
      tier(4.5, 2.5, 1.5, "sun", "pine", "leaf") +
      tier(5.5, 1.5, 1, "sun", "moss", "leaf") +
      tier(6.5, 1, 1, "gold", "leaf", "sun")
    );
  };
  return (
    floor +
    "<g>" +
    pine(7.5, 1.5, 3, 0.5) +
    pine(1.5, 6.5, 5, 1) +
    pine(2.5, 9, 4, 0.5) +
    block(6, 8, 3.5, 1, 0.5, "sun", "dark", "leaf") +
    block(8, 9, 3.5, 0.5, 0.5, "shade", "dark", "moss") +
    "</g>"
  );
}

const contact = `<path d="M60 253l160-80 160 80-160 80Z" fill="#264361" fill-opacity=".19" filter="url(#vb-shadow)" transform="translate(0 8)"/>`;
const rules = `<g fill="none" stroke="currentColor">
  <path opacity=".45" stroke-dasharray="2 6" d="M220 37v297M28 172l192 96 192-96M28 247l192-96 192 96"/>
  <path opacity=".55" d="M36 240l184 92 184-92M60 211v63m320-63v63M216 332h8m-4-4v8"/>
</g>`;
const terrain = `<svg viewBox="0 0 440 360" class="vb-draft" aria-hidden="true">
  <defs>
    <filter id="vb-shadow" x="-30%" y="-50%" width="160%" height="200%">
      <feGaussianBlur stdDeviation="8"/>
    </filter>
    <g id="vb-torch"><path d="M234 160l6 3v19l-6-3Z" fill="#75421c"/><path d="M240 163l6-3v19l-6 3Z" fill="#ca7634"/><path d="M234 159v-8h3v-6h6v6h3v10l-6 3-6-3Z" fill="#fe9b24"/><path d="M237 154h6v6h-6Z" fill="#fffcbc"/></g>
  </defs>
  ${contact}
  ${rules}
  <path d="M60 252V125l160-80 160 80v127M60 125l160 80 160-80M220 205v127" fill="none" stroke="currentColor" stroke-width=".8" stroke-dasharray="4 4"/>
  <g id="vb-world" stroke="var(--vb-line)" stroke-width="var(--vb-width, .9)" stroke-linejoin="round">${landscape()}</g>
  <use class="vb-ignite" href="#vb-torch"/>
  <path d="M60 125l160 80 160-80M220 205v127" fill="none" stroke="#516e89" stroke-width=".8" opacity=".42" stroke-dasharray="4 4"/>
  <path d="M57 125h6m-3-3v6m157 77h6m-3-3v6m157-80h6m-3-3v6" stroke="#215681" stroke-width="1.4"/>
</svg>`;

const relay = `<svg viewBox="0 0 440 360" aria-hidden="true" class="vb-relay">
  <defs>
    <linearGradient id="vb-film" x2="1" y2="1">
      <stop stop-color="#1193e4" stop-opacity=".72"/>
      <stop offset=".4" stop-color="#9edcfe" stop-opacity=".82"/>
      <stop offset=".67" stop-color="#3eaff2" stop-opacity=".87"/>
      <stop offset="1" stop-color="#045ed0" stop-opacity=".95"/>
    </linearGradient>
    <linearGradient id="vb-edge">
      <stop stop-color="#196ab4"/>
      <stop offset=".49" stop-color="#0351a9"/>
      <stop offset=".50" stop-color="#2eb9fc"/>
      <stop offset=".69" stop-color="#85deff"/>
      <stop offset="1" stop-color="#0a74de"/>
    </linearGradient>
    <radialGradient id="vb-lit">
      <stop stop-color="#fbfeff"/>
      <stop offset=".3" stop-color="#ebfbff" stop-opacity=".45"/>
      <stop offset="1" stop-color="#1baaf4" stop-opacity="0"/>
    </radialGradient>
    <g id="vb-slice" stroke="#116db7" stroke-width="1.15">
      <path d="M84 186l136 68 136-68v-4L220 250 84 182Z" fill="url(#vb-edge)"/>
      <path d="M84 182l136-68 136 68-136 68Z" fill="url(#vb-film)"/>
      <path d="M101 182l119-59 119 59-119 59Z" stroke="#f8fdff" stroke-width="1.35" fill="none"/>
    </g>
    <g id="vb-unit">
      <path d="M-8 0 0 4v9l-8-4Z" fill="#0259b5"/>
      <path d="M8 0 0 4v9l8-4Z" fill="#179ce8"/>
      <path d="M-8 0 0-4 8 0 0 4Z" fill="#89d8ff"/>
    </g>
  </defs>
  <path d="M84 256l136-68 136 68-136 68Z" fill="#0065b0" fill-opacity=".22" filter="url(#vb-shadow)"/>
  <path d="M220 21V332M84 84V270M356 84V270M152 59V296M288 59V296M118 86V283M322 86V283" stroke="currentColor" stroke-dasharray="2 5"/>
  <g class="vb-slab vb-lower"><use href="#vb-slice" y="54"/>
  <ellipse cx="220" cy="235" rx="121" ry="54" fill="url(#vb-lit)"/>
  <g class="vb-packets">
    <use href="#vb-unit" x="118" y="215"/>
    <use href="#vb-unit" x="152" y="233"/>
    <use href="#vb-unit" x="288" y="232"/>
    <use href="#vb-unit" x="322" y="170"/>
  </g>
  </g><g class="vb-slab vb-middle"><use href="#vb-slice"/>
  <ellipse cx="220" cy="182" rx="126" ry="58" fill="url(#vb-lit)"/>
  <g class="vb-packets vb-echo">
    <use href="#vb-unit" x="288" y="158"/>
    <use href="#vb-unit" x="220" y="196"/>
    <use href="#vb-unit" x="152" y="143"/>
  </g>
  </g><g class="vb-slab vb-upper"><use href="#vb-slice" y="-54"/>
  <ellipse cx="220" cy="128" rx="118" ry="51" fill="url(#vb-lit)"/>
  <path d="M118 111l136 68m-102-85 136 68m-102-85 136 68M118 145l136-68m-102 85 136-68m-102 85 136-68" fill="none" stroke="#effbff" stroke-width=".7"/>
  <g class="vb-packets">
    <use href="#vb-unit" x="152" y="91"/>
    <use href="#vb-unit" x="220" y="49"/>
    <use href="#vb-unit" x="254" y="115"/>
    <use href="#vb-unit" x="288" y="63"/>
  </g></g>
</svg>`;

const result = `<svg viewBox="0 0 440 360" class="vb-render" aria-hidden="true">
  <defs>
    <radialGradient id="vb-glow">
      <stop stop-color="#fff8be"/>
      <stop offset=".25" stop-color="#ffaf4a" stop-opacity=".8"/>
      <stop offset="1" stop-color="#e97439" stop-opacity="0"/>
    </radialGradient>
    <linearGradient id="vb-gold" x2="0" y2="1">
      <stop stop-color="#ffca4d"/>
      <stop offset="1" stop-color="#f68117"/>
    </linearGradient>
    <linearGradient id="vb-rays" x1="1" y1="0" x2="0" y2="1">
      <stop stop-color="#ffda75" stop-opacity=".45"/>
      <stop offset=".9" stop-color="#ffa355" stop-opacity="0"/>
    </linearGradient>
    <linearGradient id="vb-flow" x2="0" y2="1">
      <stop stop-color="#9cf5ff"/>
      <stop offset="1" stop-color="#0d3150"/>
    </linearGradient>
  </defs>
  ${contact}
  <g class="vb-sun"><circle cx="268" cy="81" r="81" fill="url(#vb-glow)" opacity=".7"/>
  <circle cx="268" cy="81" r="27" fill="url(#vb-gold)"/>
  <path d="M180 84h75v-3h-26v-3h-24v4h-25Zm96 10h100v-2h-36v-6h-30v4h-34Z" fill="#f3b361" opacity=".86"/></g>
  <use href="#vb-world"/>
  <g class="vb-lightpass"><path d="M236 288l64-32v36l-64 32Z" fill="url(#vb-flow)"/>
  <path d="M236 288l64-32M244 284v16m8-20v9m18-18v25m12-31v15m9-20v22" stroke="#fffed9" opacity=".65"/>
  <path class="vb-ripple" d="M207 187h14m-10 4h18m-5 11h13m-8 7h10m-7 14h15m-12 9h10m0 9h6m4 4h9m-21 14h20m-2 8h10" stroke="#fff6c7" stroke-width="2"/>
  <path fill="url(#vb-rays)" d="M249 95 84 221 153 231 258 94ZM268 100 156 262 170 267 273 100Z"/>
  <path fill="#ffde8f" d="M188 141h3v3h-3ZM228 123h2v2h-2ZM173 161h2v2h-2ZM219 150h3v3h-3ZM196 117h2v2h-2Z"/>
  <use href="#vb-torch"/><circle cx="240" cy="154" r="41" fill="url(#vb-glow)" opacity=".9"/>
  <ellipse class="vb-flare" cx="276" cy="144" rx="128" ry="88" fill="url(#vb-glow)" opacity=".33"/></g>
  <g class="vb-proof vb-draft"><use href="#vb-world"/></g>
</svg>`;

export function bridge(t) {
  const stages = [
    [terrain, "Minecraft", t("World state and gameplay", "世界状态与游戏逻辑")],
    [relay, "Fabric", t("Scene synchronization", "同步网格、光源与相机")],
    [result, "Unreal Engine", t("Lighting and rendering", "光照与最终画面")],
  ];
  return `<ol class="vb-sequence">${stages
    .map(
      ([art, name, detail]) =>
        `<li>${art}<div><strong>${name}</strong><span>${detail}</span></div></li>`,
    )
    .join(
      "",
    )}</ol><button type="button" class="vb-replay" hidden><svg aria-hidden="true" width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M3 11a9 9 0 1 1 2.4 7M3 4v7h7"/></svg>${t("Replay animation", "重播演示")}</button>`;
}
