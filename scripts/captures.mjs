import { mkdir, readFile, stat, rename, writeFile } from "node:fs/promises";
import { spawnSync } from "node:child_process";
import { join } from "node:path";
import sharp from "sharp";
import { originals, widths } from "../src/photos.mjs";
import { reels } from "../src/reels.mjs";
import { structures } from "../src/structures.mjs";

// All sources are relative to the capture archive, outside the production tree.
// The horizontal offset of the 810 × 1440 window is an editorial decision per shot.
const takes = {
  wilds: ["shoot3/OnWilds", 1148],
  nether: ["shoot3/OnNether", 1256],
  monument: ["shoot3/OnMonumentDive"],
  trials: ["shoot3/OnTrials"],
  ancient: ["shoot3/OnAncient"],
  village: ["shoot3/OnVillage"],
  orrery: ["lightset3/OnOrreryFlight", 964],
};
const root = process.env.CAPTURES;
if (!root)
  throw Error(
    "Set CAPTURES to the root containing shoot/, shoot3/ and lightset3/",
  );
const target = "media/cinema";
const studies = "media/structures";
for (const folder of [target, studies])
  await mkdir(folder, { recursive: true });
const ids = new Set(process.argv.slice(2));
const known = new Set(
  [...originals, ...reels, ...structures].map(([id]) => id),
);
for (const id of ids) if (!known.has(id)) throw Error("Unknown capture: " + id);
const selected = (id) => !ids.size || ids.has(id);
sharp.concurrency(2);
for (const [id, source] of originals) {
  if (source.startsWith("v033/") || !selected(id)) continue;
  const input = join(
    root,
    /^(?:shoot3|lightset3|shoot)\//.test(source)
      ? source
      : join("shoot", source),
  );
  const meta = await sharp(input).metadata();
  const sizes = widths(source);
  if (meta.width < sizes.at(-1) || meta.width * 9 !== meta.height * 16)
    throw Error("Invalid source dimensions for " + source);
  for (const w of sizes) {
    const dst = join(target, id + "-" + w + ".webp");
    await sharp(input)
      .resize(w)
      .webp({
        quality: w === sizes.at(-1) ? 93 : w >= 1120 ? 88 : 84,
        effort: 5,
      })
      .toFile(dst);
  }
  console.log("still", id, meta.width, meta.height);
}

function run(bin, args, binary = false) {
  const result = spawnSync(
    bin,
    ["-hide_banner", "-loglevel", "error", ...args],
    { maxBuffer: 20_000_000, encoding: binary ? null : "utf8" },
  );
  if (result.error) throw result.error;
  if (result.status !== 0) throw Error(bin + " failed: " + result.stderr);
  return result.stdout;
}
async function encode(id, hero) {
  if (!selected(id)) return;
  if (!takes[id]) throw Error("Missing camera source for " + id);
  const [where, crop] = takes[id];
  const folder = join(root, where),
    raw = join(folder, "pass_clean.bgra");
  const frames = hero ? 450 : 360;
  const meta = Object.fromEntries(
    (await readFile(join(folder, "pass_clean.meta.txt"), "utf8"))
      .trim()
      .split(/\r?\n/)
      .map((row) => row.split("=")),
  );
  if (
    meta.pass !== "clean" ||
    Number(meta.fps) !== 60 ||
    Number(meta.frames) !== frames ||
    Number(meta.width) !== 2560 ||
    Number(meta.height) !== 1440 ||
    (await stat(raw)).size !== 2560 * 1440 * 4 * frames
  )
    throw Error("Unexpected fixed-time capture for " + id);
  if (hero && (!Number.isInteger(crop) || crop < 0 || crop + 810 > 2560))
    throw Error("Invalid portrait framing");
  for (const small of [false, true]) {
    const tall = hero && small;
    const name = hero
      ? id + (small ? "-tall" : "-wide")
      : id + (small ? "-mobile" : "");
    const out = join(hero ? target : studies, name);
    const [w, h] = tall ? [720, 1280] : small ? [1280, 720] : [1920, 1080];
    const temp = out + ".part.mp4";
    const vf =
      (tall ? "crop=810:1440:" + crop + ":0," : "") +
      "scale=" +
      w +
      ":" +
      h +
      ":flags=lanczos:out_color_matrix=bt709,setsar=1,format=yuv420p";
    run("ffmpeg", [
      "-nostdin",
      "-y",
      "-threads",
      "1",
      "-filter_threads",
      "2",
      "-f",
      "rawvideo",
      "-pixel_format",
      "bgra",
      "-video_size",
      "2560x1440",
      "-framerate",
      "60",
      "-i",
      raw,
      "-frames:v",
      String(frames),
      "-an",
      "-vf",
      vf,
      "-c:v",
      "libx264",
      "-threads",
      "3",
      "-preset",
      id === "wilds" ? "slow" : "medium",
      "-g",
      "120",
      "-crf",
      id === "wilds" ? "23" : small ? "21" : "20",
      "-profile:v",
      "high",
      "-colorspace",
      "bt709",
      "-color_primaries",
      "bt709",
      "-color_trc",
      "bt709",
      "-movflags",
      "+faststart",
      temp,
    ]);
    const {
      streams: [v],
    } = JSON.parse(
      run("ffprobe", [
        "-threads",
        "2",
        "-count_frames",
        "-show_streams",
        "-of",
        "json",
        temp,
      ]),
    );
    if (
      v.width !== w ||
      v.height !== h ||
      v.avg_frame_rate !== "60/1" ||
      Number(v.nb_read_frames) !== frames ||
      v.pix_fmt !== "yuv420p" ||
      v.color_space !== "bt709"
    )
      throw Error("Encode verification failed for " + name);
    await rename(temp, out + ".mp4");
    if (hero || !small) {
      const png = run(
        "ffmpeg",
        [
          "-nostdin",
          "-threads",
          "2",
          "-i",
          out + ".mp4",
          "-frames:v",
          "1",
          "-f",
          "image2pipe",
          "-c:v",
          "png",
          "-",
        ],
        true,
      );
      // The first poster is on the critical path. AVIF keeps the full mobile
      // frame; WebP also serves older clients and manually selected scenes.
      const opening = id === reels[0][0];
      if (opening) {
        const avif = await sharp(png)
          .resize(tall ? 720 : 1600)
          .avif({
            quality: tall ? 54 : 57,
            effort: 5,
            chromaSubsampling: "4:2:0",
          })
          .toBuffer();
        if (tall && avif.length > 103000)
          throw Error("Check opening AVIF weight and detail");
        await writeFile(out + ".avif", avif);
        console.log(name, "AVIF", avif.length);
      }
      if (id === structures[0][0]) {
        const preview = await sharp(png)
          .resize(288, 162)
          .webp({ quality: 62, effort: 6 })
          .toBuffer();
        if (preview.length > 9000)
          throw Error("Check architecture preview size");
        await writeFile(out + "-preview.webp", preview);
      }
      const quality = tall ? (opening ? 76 : 82) : 86;
      const webp = await sharp(png)
        .resize(tall ? (opening ? 576 : 640) : 1600)
        .webp({ quality, effort: 6 })
        .toBuffer();
      if (tall && opening && webp.length > 111000)
        throw Error("Check fallback WebP weight and detail");
      await writeFile(out + ".webp", webp);
      console.log(name, "WebP", quality, webp.length);
    }
    console.log(
      name,
      w,
      h,
      frames,
      Number(v.duration),
      (await stat(out + ".mp4")).size,
    );
  }
}
for (const [id] of reels) await encode(id, true);
for (const [id] of structures) await encode(id, false);
