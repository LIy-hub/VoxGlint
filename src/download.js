import { repo, endpoint, normalize, describe, size } from "./github.js";
const $ = (id) => document.getElementById(id);
const t = (en, zh) => (document.documentElement.lang === "en" ? en : zh);
const api = $("snapshot").dataset.api || endpoint;
$("retry").hidden = false;
const snapshot = normalize(JSON.parse($("snapshot").textContent));
const cacheKey = "voxglint:github:1";
let current = snapshot,
  cachedAt = 0;
try {
  const entry = JSON.parse(localStorage.getItem(cacheKey));
  if (entry && entry.at <= Date.now() && entry.at > 0) {
    const data = normalize(entry.data);
    if (Date.parse(data.published_at) >= Date.parse(snapshot.published_at)) {
      current = data;
      cachedAt = entry.at;
    }
  }
} catch {
  /* Browsers may disable storage. Live checks still work. */
}
function display(data) {
  const { primary, others } = describe(data);
  const tag = data.tag_name;
  $("tag").textContent = tag;
  $("date").textContent = data.published_at.slice(0, 10) + " UTC";
  $("notes").href = data.html_url;
  $("main-download").href = primary?.browser_download_url || data.html_url;
  $("main-download").textContent = primary
    ? t("Download for Windows", "下载 Windows 版")
    : t("Open release on GitHub", "前往 GitHub 发布页");
  $("package").textContent = primary
    ? primary.name + " · " + size(primary.size)
    : t(
        "Check the release notes for installation instructions.",
        "请查阅该版本发布说明中的安装方式。",
      );
  $("files").replaceChildren(
    ...others.map((file) => {
      const link = document.createElement("a");
      link.href = file.browser_download_url;
      link.textContent = file.name + " · " + size(file.size) + " ↓";
      return link;
    }),
  );
  $("hash").hidden = !primary?.digest;
  $("hash-value").textContent = primary?.digest?.slice(7) || "";
  $("different").hidden = tag === "v0.32.0";
}
async function check(force = false) {
  const status = $("status"),
    retry = $("retry");
  display(current);
  if (!force && cachedAt && Date.now() - cachedAt < 900000) {
    status.textContent = t(
      "GitHub · checked within 15 minutes",
      "GitHub · 15 分钟内已核对",
    );
    return;
  }
  retry.disabled = true;
  status.textContent = t("Checking GitHub…", "正在核对 GitHub…");
  try {
    const response = await fetch(api, {
      signal: AbortSignal.timeout(10000),
      cache: "no-store",
      credentials: "omit",
    });
    if (!response.ok) throw Error(String(response.status));
    current = normalize(await response.json());
    cachedAt = Date.now();
    display(current);
    status.textContent = t("Latest release on GitHub", "GitHub 最新正式版");
    try {
      localStorage.setItem(
        cacheKey,
        JSON.stringify({ at: cachedAt, data: current }),
      );
    } catch {
      /* optional cache */
    }
  } catch (err) {
    const limited = ["403", "429"].includes(err.message);
    status.textContent =
      (limited
        ? t("GitHub limited this request. ", "GitHub 请求受限。")
        : t("GitHub unavailable. ", "暂时无法连接 GitHub。")) +
      t("Showing saved release.", "显示上次保存的版本。");
  } finally {
    retry.disabled = false;
  }
}
$("retry").addEventListener("click", () => check(true));
check();
