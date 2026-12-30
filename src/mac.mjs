import { repo, size } from "./github.js";

// macOS is a standalone preview, separate from the stable Windows snapshot.
export const mac = {
  tag: "v0.33.0-mac-arm64-mc26.2-6bf6733",
  file: "VoxGlint-Mac-arm64-mc26.2-6bf6733.zip",
  bytes: 929999479,
  digest: "95534dd0f9d052345f9e314ccc1e24c683f5dc58c311062bd0f6e6bf2a8678d5",
};

export function macPreview(t, arrow) {
  const url = repo + "/releases/download/" + mac.tag + "/" + mac.file;
  const info = repo + "/releases/tag/" + mac.tag;
  const headline = t("Apple Silicon · Preview", "Apple Silicon · 独立预览版");
  const requirements = t(
    'For <span class="term">Apple Silicon</span> Macs with <span class="term">macOS 14 or later</span>. Supports only <span class="term">Minecraft Java Edition 26.2</span>. Requires <span class="term">Java 25</span> and <span class="term">Fabric Loader 0.19.5+</span>.',
    '<span class="term">适用于搭载 Apple 芯片的 Mac，</span><span class="term">需 macOS 14 或更高版本。</span><span class="term">仅支持 Minecraft Java 版 26.2。</span><span class="term">需 Java 25</span> 和 <span class="term">Fabric Loader 0.19.5+。</span>',
  );
  const notice = t(
    "Testing was limited to terrain loading and rain on an M1 Pro. Start with the Balanced preset. This UE 5.8.4 Development build uses ad hoc signing, is not notarized by Apple and runs without App Sandbox.",
    "目前仅在 M1 Pro 上验证过地形加载和降雨，建议先选「均衡」画质。此包为 UE 5.8.4 Development 构建，使用本地 ad hoc 签名，未经 Apple 公证，未启用 App Sandbox。",
  );
  const checksum = url + ".sha256";
  const panel = `<aside id="mac-panel" aria-label="${headline}">
  <div class="status-line"><span>${headline}</span></div>
  <div class="download-meta"><strong>v0.33.0</strong><span>arm64 · 6bf6733</span></div>
  <a class="button" id="mac-download" href="${url}">${t("Download Mac preview", "下载 Mac 预览版")}</a>
  <span class="mac-file">${mac.file}<wbr> <span class="file-size">${size(mac.bytes)}</span></span>
  <a id="mac-checksum" href="${checksum}">${t("Download checksum (.zip.sha256)", "下载校验文件（.zip.sha256）")} ↓</a>
  <details id="mac-hash"><summary>${t("Verify SHA-256", "核对 SHA-256")}</summary><code id="mac-hash-value">${mac.digest}</code>${arrow("docs.html#mac-verify", t("How to verify", "校验方法"))}</details>
  <a href="docs.html#macos">${t("Mac installation guide", "Mac 安装指南")} →</a>
  <a id="mac-notes" href="${info}">${t("Mac release notes", "Mac 版发布说明")} ↗</a>
  <p class="mac-notice">${notice}</p>
  </aside>`;
  const install = `<p>${requirements}</p><p>${notice}</p>
  <ol class="install-steps">
  <li><strong><span class="step-index">01</span>${t("Extract the entire archive", "完整解压")}</strong><p>${t("Verify the ZIP using the instructions below. Extract the whole archive and keep the <code>Mac/</code> folder in place.", "按下方说明核对 SHA-256，再完整解压 ZIP。保留 <code>Mac/</code> 子目录及原有结构。")}</p></li>
  <li><strong><span class="step-index">02</span>${t("Install the bundled mod", "安装随包模组")}</strong><p>${t("Follow the included README. Copy <code>voxglint-0.33.0.jar</code> to the <code>mods/</code> folder of your Fabric 26.2 instance. Remove other VoxGlint JARs first.", "先移出旧版 VoxGlint。按包内 README，将 <code>voxglint-0.33.0.jar</code> 放入 Fabric 26.2 实例的 <code>mods/</code> 目录。")}</p></li>
  <li><strong><span class="step-index">03</span>${t("Start the renderer first", "先启动渲染器")}</strong><p>${t("Double-click <code>Start.command</code>. For a custom game directory, run <code>./Start.command &quot;/path/to/instance&quot;</code> in Terminal from the extracted folder. Wait for the renderer window before launching Fabric 26.2. The renderer uses local port <code>39182</code>. Run only one instance at a time.", "双击 <code>Start.command</code>。若使用自定义游戏目录，请在解压目录打开终端，执行 <code>./Start.command &quot;/你的实例目录&quot;</code>。待渲染窗口打开后再启动 Fabric 26.2。渲染器使用本地端口 <code>39182</code>，一次只运行一个实例。")}</p></li></ol>
  <h3 id="mac-verify">${t("Verify the Mac archive", "校验 Mac 版压缩包")}</h3>
  <p>${t("Run this command in Terminal from the download folder. Compare the result with the value below and the matching checksum file. If they differ, do not open the ZIP.", "在下载目录打开终端，执行下方命令。将结果与下方校验值及同名校验文件逐位比对。若有差异，请勿打开压缩包。")}</p>
  <p><a class="inline-link" href="${checksum}">${mac.file}.sha256 ↓</a></p>
  <pre><code>shasum -a 256 "${mac.file}"</code></pre>
  <pre><code>${mac.digest}</code></pre>
  ${arrow("download.html#macos", t("Mac preview", "Mac 预览版"))}`;
  return { panel, install, requirements };
}
