import sharp from "sharp";
import { readFile } from "node:fs/promises";
// Deterministic, edge-wrapped grain. Render once at build preparation time.
const size = 384;
let seed = 1227;
function random() {
  seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
  return seed / 4294967296;
}
function noise() {
  return random() + random() + random() - 1.5;
}
const field = Float32Array.from({ length: size ** 2 }, () => noise() * 6.3);
const index = (x, y) => ((y + size) % size) * size + ((x + size) % size);
// Low-frequency mottling, with no seams at the edges of the tile.
for (const [step, amplitude] of [
  [6, 2.6],
  [24, 2.1],
  [64, 1.5],
]) {
  const grid = Float32Array.from(
    { length: (size / step) ** 2 },
    () => noise() * amplitude,
  );
  const n = size / step;
  const sample = (x, y) => grid[(y % n) * n + (x % n)];
  for (let y = 0; y < size; y++)
    for (let x = 0; x < size; x++) {
      const u = Math.floor(x / step),
        v = Math.floor(y / step),
        fx = x / step - u,
        fy = y / step - v;
      const row = (j) => sample(u, j) * (1 - fx) + sample(u + 1, j) * fx;
      field[index(x, y)] += row(v) * (1 - fy) + row(v + 1) * fy;
    }
}
// Short irregular paper fibres.
for (let k = 0; k < 1450; k++) {
  let x = random() * size,
    y = random() * size,
    a = random() * Math.PI * 2;
  const length = 2 + random() ** 2 * 11,
    tone = (random() - 0.42) * 11;
  for (let i = 0; i < length; i++) {
    field[index(Math.floor(x), Math.floor(y))] +=
      tone * Math.sin((Math.PI * i) / length);
    a += noise() * 0.19;
    x += Math.cos(a);
    y += Math.sin(a);
  }
}
const buffer = Buffer.alloc(size * size * 3);
field.forEach((f, i) =>
  [29, 26, 22].forEach((base, c) => {
    buffer[3 * i + c] = Math.max(0, Math.round(base + f));
  }),
);
await sharp(buffer, { raw: { width: size, height: size, channels: 3 } })
  .webp({ lossless: true, effort: 6 })
  .toFile("media/paper.webp");
const mark = await readFile("src/voxglint.svg");
for (const w of [48, 180])
  await sharp(mark, { density: 288 })
    .resize(w, w)
    .png()
    .toFile(`media/voxglint-${w}.png`);
