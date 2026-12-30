import { mkdir, access } from "node:fs/promises";
import { spawnSync } from "node:child_process";
import { join } from "node:path";
import sharp from "sharp";
import { originals, widths } from "../src/photos.mjs";
const dir = process.env.CAPTURES;
if (!dir) throw Error("Set CAPTURES to the 0.33.0 camera session root");
const out = "media/cinema";
await mkdir(out, { recursive: true });
sharp.concurrency(2);
const encode = (args) => {
  const r = spawnSync(
    "ffmpeg",
    [
      "-nostdin",
      "-hide_banner",
      "-loglevel",
      "error",
      "-y",
      "-threads",
      "2",
      ...args,
    ],
    { stdio: "inherit" },
  );
  if (r.status !== 0) throw Error("FFmpeg failed: " + args.at(-1));
};
const reels = [
  ["inlet", "OnSunset", 0, 1060],
  ["grove", "OnBay", 336, 1020],
  ["coast", "OnForest", 168, 736],
];
const ids = process.argv.slice(2);
for (const [id, source] of originals) {
  if (source.startsWith("v033/") || (ids.length && !ids.includes(id))) continue;
  for (const w of widths(source))
    await sharp(join(dir, source))
      .resize(w)
      .webp({ quality: w === 1920 ? 93 : 85 })
      .toFile(out + "/" + id + "-" + w + ".webp");
}
for (const [id, scene, start, crop] of reels) {
  if (ids.length && !ids.includes(id)) continue;
  const raw = join(dir, scene, "pass_clean.bgra");
  await access(raw);
  for (const shape of ["wide", "tall"]) {
    const target = out + "/" + id + "-" + shape;
    const narrow = shape === "tall";
    encode([
      "-f",
      "rawvideo",
      "-pixel_format",
      "bgra",
      "-video_size",
      "1920x1080",
      "-framerate",
      "24",
      "-skip_initial_bytes",
      String(1920 * 1080 * 4 * start),
      "-i",
      raw,
      "-frames:v",
      "168",
      "-vf",
      (narrow ? "crop=608:1080:" + crop + ":0," : "") +
        "scale=out_color_matrix=bt709,format=yuv420p",
      "-c:v",
      "libx264",
      "-threads",
      "3",
      "-preset",
      "fast",
      "-crf",
      narrow ? "22" : "22",
      "-colorspace",
      "bt709",
      "-color_primaries",
      "bt709",
      "-color_trc",
      "bt709",
      "-movflags",
      "+faststart",
      target + ".mp4",
    ]);
    encode([
      "-i",
      target + ".mp4",
      "-frames:v",
      "1",
      "-quality",
      "84",
      target + ".webp",
    ]);
  }
}
