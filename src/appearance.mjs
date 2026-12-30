// Only the early preference read runs inline, before the stylesheet. The
// preview server permits this exact script via a content hash.
export const restoreTheme = `try{const t=localStorage.getItem("voxglint.theme");if(t==="light"||t==="dark"){document.documentElement.dataset.theme=t;document.getElementById("night-chrome").media=t==="dark"?"all":"not all"}}catch{}`;

// The build emits the same palette for a manual choice and an OS preference.
// System mode stays entirely in CSS, even with scripting disabled.
const night = `
  color-scheme: dark;
  --paper: #08090c;
  --mist: #17191e;
  --raised: #292c33;
  --ink: #f5f5f7;
  --copy: #d3d5da;
  --mute: #acb0ba;
  --line: #ffffff26;
  --glass: rgba(12, 13, 17, 0.88);
  --hairline: #ffffff1a;
  --blue: #70b7ff;
  --stable: #72d9b8;
  --diagram: #90aec9;
`;
export const nightStyles = `
:root[data-theme="dark"] {${night}}
@media (prefers-color-scheme: dark) {
  :root:not([data-theme]) {${night}  }
}
`;

export function appearance(t, icon) {
  const title = t("Appearance", "外观");
  const choices = [
    ["system", t("Use system setting", "跟随系统")],
    ["light", t("Light", "浅色")],
    ["dark", t("Dark", "深色")],
  ];
  return `<div class="appearance">
    <button id="theme-toggle" type="button" aria-label="${title}" aria-controls="theme-options" aria-expanded="false">${choices.map(([value]) => icon(value)).join("")}</button>
    <fieldset id="theme-options" hidden>
      <legend class="sr">${title}</legend>
      ${choices.map(([value, label]) => `<label><input type="radio" name="appearance" value="${value}" autocomplete="off"><span>${icon(value)}${label}${icon("check")}</span></label>`).join("")}
    </fieldset>
  </div>`;
}
