import coverage from "../media/fonts/headings.json" with { type: "json" };

const latin = "Geist-Latin.woff2";
export const fontFiles = [
  latin,
  ...Object.keys(coverage),
  "Geist-OFL.txt",
  "NotoSansSC-OFL.txt",
];

// The Chinese sets are disjoint. The browser only requests the characters
// used in headings on this page, even before the font file has been fetched.
export function fontFaces(revisions) {
  function face(family, file, weight, characters) {
    const path = "assets/fonts/" + file;
    const range = characters
      ? "unicode-range:" +
        Array.from(
          characters,
          (c) => "U+" + c.codePointAt(0).toString(16),
        ).join(",") +
        ";"
      : "";
    return `@font-face{font-family:"${family}";font-style:normal;font-weight:${weight};font-display:swap;src:url("./${path}?v=${revisions.get(path)}") format("woff2");${range}}\n`;
  }
  return (
    face("Geist Web", latin, "400 700") +
    Object.entries(coverage)
      .map(([file, chars]) => face("Noto SC Display", file, "635", chars))
      .join("")
  );
}
