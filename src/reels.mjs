// Display order and accessible labels live next to the localized site copy.
export const reels = [
  [
    "wilds",
    "Overworld · River light",
    "主世界 · 林间水道",
    "Overworld",
    "主世界",
  ],
  ["nether", "Nether · Lava falls", "下界 · 熔岩瀑布", "Nether", "下界"],
  [
    "orrery",
    "Built in game · Amber Orrery",
    "人工造景 · 琥珀星仪",
    "Orrery",
    "琥珀星仪",
  ],
];
export const reelFiles = reels.flatMap(([id]) =>
  ["wide", "tall"].flatMap((shape) =>
    (id === reels[0][0] ? ["avif", "webp", "mp4"] : ["webp", "mp4"]).map(
      (ext) => id + "-" + shape + "." + ext,
    ),
  ),
);
