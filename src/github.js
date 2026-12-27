export const repo = "https://github.com/LIy-hub/VoxGlint";
export const endpoint =
  "https://api.github.com/repos/LIy-hub/VoxGlint/releases/latest";
export function normalize(data) {
  const { tag_name: tag, published_at: date, html_url: url, assets } = data;
  if (
    data.draft ||
    data.prerelease ||
    typeof tag !== "string" ||
    !/^v?[0-9][\w.+-]*$/.test(tag) ||
    url !== repo + "/releases/tag/" + tag ||
    typeof date !== "string" ||
    !/^\d{4}-\d{2}-\d{2}T[0-9:.]+Z$/.test(date) ||
    !Number.isFinite(Date.parse(date)) ||
    !Array.isArray(assets)
  )
    throw Error("Invalid GitHub release");
  const files = assets
    .filter((a) => a.state === "uploaded")
    .map(({ name, size, digest, browser_download_url: href }) => {
      if (
        typeof name !== "string" ||
        !name ||
        /[\/\\\x00-\x1f]/.test(name) ||
        !Number.isSafeInteger(size) ||
        size < 0 ||
        /[<>"'`]/.test(name) ||
        typeof href !== "string" ||
        /[<>"'\\\s]/.test(href) ||
        !href.startsWith(repo + "/releases/download/") ||
        decodeURIComponent(new URL(href).pathname) !==
          `/LIy-hub/VoxGlint/releases/download/${tag}/${name}` ||
        /[?#]/.test(href)
      )
        throw Error("Invalid GitHub asset");
      return {
        name,
        size,
        digest: /^sha256:[a-f0-9]{64}$/i.test(digest) ? digest : null,
        browser_download_url: href,
        state: "uploaded",
      };
    });
  return { tag_name: tag, html_url: url, published_at: date, assets: files };
}
export function describe(data) {
  const primary = data.assets.find(
    (a) => a.name === `VoxGlint-${data.tag_name}-Windows-x64.zip`,
  );
  return { primary, others: data.assets.filter((a) => a !== primary) };
}
export function size(bytes) {
  if (bytes < 1024) return bytes + " B";
  return bytes < 1048576
    ? (bytes / 1024).toFixed(1) + " KiB"
    : (bytes / 1048576).toFixed(1) + " MiB";
}
