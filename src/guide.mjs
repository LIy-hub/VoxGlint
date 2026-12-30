import { macPreview } from "./mac.mjs";
import { repo, describe, size } from "./github.js";
const versions = [
  ["26.4.1", 25, "0.20.1"],
  ["26.3", 25, "0.19.5"],
  ["26.2", 25, "0.19.5"],
  ["1.21.1", 21, "0.16.14"],
  ["1.20.1", 17, "0.16.14"],
];
const html = (s) =>
  s
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;");
const guideVersion = "0.33.0";
const guideTag = `v${guideVersion}`;
const bundle = `VoxGlint-${guideTag}-Windows-x64.zip`;
const renderer = `VoxGlint-Renderer-${guideTag}-Windows-x64.zip`;
export function guide({ t, intro, release, arrow, img }) {
  const mac = macPreview(t, arrow);
  const table = `<table><caption>${guideTag} · ${t("Select one JAR per instance", "每个实例只选一个 JAR")}</caption><thead><tr><th scope="col">Minecraft</th><th scope="col">Java</th><th scope="col">Fabric Loader</th><th scope="col">JAR</th></tr></thead><tbody>${versions.map(([mc, java, loader]) => `<tr><th scope="row">${mc}</th><td>${java}</td><td>${loader}+</td><td><code>Fabric/${mc}/voxglint-${mc === "26.2" ? "" : "mc" + mc + "-"}${guideVersion}.jar</code></td></tr>`).join("")}</tbody></table>`;
  const requirements = t(
    "Windows x64 with DirectX 12 and Shader Model 6. The Unreal Engine runtime is included. No editor installation is required.",
    "Windows x64，显卡和驱动需支持 DirectX 12 与 Shader Model 6。渲染器已包含虚幻引擎运行库，无需安装编辑器。",
  );
  const steps = [
    [
      t("Prepare the instance", "准备游戏实例"),
      t(
        "Close Minecraft. Check the Java and Fabric versions below. Back up your instance before updating. For launchers with version isolation, work inside the selected version’s directory.",
        "关闭游戏，按下表核对 Java 和 Fabric 版本。升级前备份实例。如果启动器开启了版本隔离，请进入目标版本自己的游戏目录。",
      ),
    ],
    [
      t("Extract the outer ZIP", "解压外层整合包"),
      t(
        `Check the download against SHA256SUMS.txt, then extract <code>${bundle}</code>. Leave the renderer ZIP inside it intact. The GitHub source archives do not include the Windows renderer.`,
        `按 SHA256SUMS.txt 校验下载文件，再解压 <code>${bundle}</code>。保留内层渲染器 ZIP，稍后在游戏里导入。GitHub 的源码压缩包不含 Windows 渲染器。`,
      ),
    ],
    [
      t("Install one Fabric mod", "安装一个 Fabric 模组"),
      t(
        "Move older VoxGlint JARs out of <code>mods/</code>. In <code>Fabric/</code>, open the folder for your Minecraft version and copy its JAR into <code>mods/</code>. Only the 26.2 JAR omits the Minecraft version from its name.",
        "移出 <code>mods/</code> 里的旧版 VoxGlint。在 <code>Fabric/</code> 下打开对应 Minecraft 版本的文件夹，将其中的主 JAR 复制到 <code>mods/</code>。只有 26.2 的 JAR 文件名省略了游戏版本。",
      ),
    ],
    [
      t("Import the inner ZIP", "导入内层渲染器"),
      t(
        `Launch Fabric and choose VoxGlint Renderer → Import offline ZIP on the title screen. Select <code>${renderer}</code>. Restart Minecraft after installation and keep its window in the foreground while the renderer connects.`,
        `启动 Fabric，在标题页打开「VoxGlint 渲染器… → 导入离线 ZIP」，选择 <code>${renderer}</code>。安装完成后重启 Minecraft，连接时让游戏窗口保持在前台。`,
      ),
    ],
  ];
  const install = `<ol class="install-steps">${steps.map(([k, v], i) => `<li><strong><span class="step-index">0${i + 1}</span>${k}</strong><p>${v}</p></li>`).join("")}</ol>`;
  const faq = [
    [
      t("The renderer never takes over.", "渲染器没有接管画面怎么办？"),
      t(
        "Finish Minecraft’s first-run accessibility setup, then return the window to the foreground. Check <code>logs/latest.log</code> and <code>/voxglint status</code>. Remove an obsolete <code>-Dminecraftue.renderer.directory</code> argument if it points to an old installation.",
        "先完成 Minecraft 首次启动的辅助功能引导，再将窗口切回前台。查看 <code>logs/latest.log</code> 和 <code>/voxglint status</code>。如果 <code>-Dminecraftue.renderer.directory</code> 仍指向旧版目录，移除这条启动参数。",
      ),
    ],
    [
      t(
        "Which ZIP should I import on Windows?",
        "Windows 导入 ZIP 时提示版本不匹配怎么办？",
      ),
      t(
        `Use the inner ZIP named <code>${renderer}</code>. Update the JAR and renderer together, even if you tried a development build of the same version. If the title screen has no installer button, open VoxGlint Settings → General &amp; Display → Manage Windows Renderer.`,
        `选择内层的 <code>${renderer}</code>。用过同版本开发版也请同时更换 JAR 和渲染器。标题页没有安装入口时，可打开「VoxGlint 渲染设置 → 概览与显示 → 管理 Windows 渲染器」。`,
      ),
    ],
    [
      t("Why are there no splashes?", "为什么看不到入水水花？"),
      t(
        "In Water, enable Interactive Water Ripples (P3) and Waterfall Mist &amp; Splashes. If you changed Natural Water, turn VoxGlint off and back on to restart the renderer.",
        "在「水体」中开启「水面交互涟漪 (P3)」和「瀑布雾气与水花」。如果改过「自然水体」，请关闭再开启 VoxGlint，让渲染器重新加载。",
      ),
    ],
    [
      t(
        "Why does HDR Output still show SDR on Windows?",
        "为什么 Windows 上的 HDR 输出仍显示 SDR？",
      ),
      t(
        "Check that Windows HDR is on for the display that contains most of the game window. If that display does not report peak brightness, choose On and set the peak manually. The settings panel shows the active format and the reason for any fallback.",
        "多屏时以游戏窗口覆盖面积最大的屏幕为准，先在 Windows 中为它开启 HDR。如果屏幕没有报告峰值亮度，可将「自动」改为「开启」，再手动设定峰值。设置页会显示实际输出格式和回退原因。",
      ),
    ],
    [
      t(
        "Does built-in PBR work with resource packs?",
        "内置 PBR 会影响资源包吗？",
      ),
      t(
        "Resource packs take priority for normal and specular maps. VoxGlint checks the base texture before adding surface details. If a pack changes the pattern, the original block’s relief will not carry over.",
        "资源包提供的法线和高光贴图优先。VoxGlint 会先比对底图，再补充材质细节。如果资源包替换了图案，就不会套用原版方块的凹凸纹理。",
      ),
    ],
    [
      t("Can I go back to vanilla?", "如何回到原版画面？"),
      t(
        "Run <code>/voxglint native</code> or turn VoxGlint off in video settings. To roll back an update, restore the previous mod and its matching renderer together.",
        "输入 <code>/voxglint native</code>，或在视频设置中关闭 VoxGlint。回退版本时，一起恢复之前的模组与配套渲染器。",
      ),
    ],
    [
      t("Do I need an RTX card on Windows?", "Windows 版需要 RTX 显卡吗？"),
      t(
        "Software Lumen, voxel DDA and raster modes do not require hardware ray tracing. The DX12 and Shader Model 6 requirements still apply. Frame rate depends on scene, resolution and hardware.",
        "软件 Lumen、体素 DDA 和光栅模式无需硬件光追，仍需满足 DX12 与 Shader Model 6 要求。帧率取决于场景、分辨率和硬件。",
      ),
    ],
    [
      t("Is there a Mac download?", "有 Mac 版下载吗？"),
      t(
        `Choose the <a class="inline-link" href="download.html#macos">Mac preview</a> for Apple Silicon and Minecraft 26.2.`,
        `搭载 Apple 芯片的 Mac 可选择独立的 <a class="inline-link" href="download.html#macos">Mac 预览版</a>，仅支持 Minecraft 26.2。`,
      ),
    ],
  ];
  const parts = [
    [
      "install",
      t("Windows installation", "Windows 安装"),
      `<p>${requirements}</p>${install}${arrow("download.html#windows", t("Download for Windows", "下载 Windows 版"))}`,
    ],
    ["macos", t("macOS installation", "macOS 安装"), mac.install],
    ["versions", t("Windows versions", "Windows 版本对照"), table],
    [
      "verify",
      t("Verify Windows ZIP", "Windows 文件校验"),
      `<p>${t("Open PowerShell in the download folder and run the following command. Compare every digit of the hash with SHA256SUMS.txt from the same GitHub release. If they differ, discard the ZIP and download it again.", "在下载目录中打开 PowerShell 并执行下方命令。将结果与同一发布页的 SHA256SUMS.txt 逐位比对。如果不一致，请弃用该 ZIP 并重新下载。")}</p><pre><code>Get-FileHash -LiteralPath "${bundle}" -Algorithm SHA256</code></pre>${arrow(repo + "/releases/tag/" + guideTag, t(`${guideTag} files and checksums`, `${guideTag} 文件与校验值`))}`,
    ],
    [
      "settings",
      t("Rendering settings", "渲染设置"),
      `<p>${t("Open Options → Video Settings → VoxGlint Settings. With Sodium, look in the upper right of Video Settings.", "打开「选项 → 视频设置 → VoxGlint 渲染设置…」。安装 Sodium 时，入口位于视频设置右上角。")}</p>
 <p>${t("Natural Water follows your quality preset. High, Raster High, Ultra and Cinematic enable it. Balanced and Performance use basic water. To override it, change Water → Natural Water, then turn VoxGlint off and back on.", "「水体 → 自然水体」默认跟随画质。高、纯光栅高、极高和电影级启用自然水体，均衡和性能使用基础水体。也可以手动开关，改动后关闭再开启 VoxGlint 即可生效。")}</p>
 <p>${t("In Sky &amp; Weather, choose Restore Preset Cloud Sampling to let Balanced, High, Raster High and Ultra adapt to GPU load. Setting a sampling scale manually locks it. Low clouds need both volumetric fog and Local Low Clouds.", "在「天空与天气」点击「恢复预设云采样」，均衡、高、纯光栅高和极高会根据显卡负载自动调整采样。手动指定采样比例会停用自动调节。想看到低云，还需同时打开体积雾和「局部低云」。")}</p>
 <p>${t("To use HDR, first enable it in Windows. Under General &amp; Display → Native HDR, set HDR Output to Auto. Enter a world and select Calibrate HDR to adjust scene and menu brightness separately. HDR disables XeSS frame generation.", "要使用 HDR，先在 Windows 中开启 HDR，再到「概览与显示 → 原生 HDR」将「HDR 输出」设为「自动」。进入世界后点「HDR 亮度校准」，可分别调整场景和界面亮度。开启 HDR 后无法使用 XeSS 帧生成。")}</p>
 <p>${t("To try voxel lighting, select Software RT under General &amp; Display → Rendering Path. Keep global illumination on. In Lighting &amp; Shadows, set Software Tracing Method to Voxel DDA. Right-click to restore Software Lumen.", "要试用体素光照，在「概览与显示 → 渲染模式」选择「软件光追」，保持全局光照开启。在「光照与阴影 → 软件光追方式」选择「体素 DDA」。右键该项即可恢复软件 Lumen。")}</p>
 <p>${t("For distant terrain, both unexplored chunk generation and multiplayer recording start disabled. Enabling generation writes chunks to the single-player Overworld save and may increase its size.", "远景的「生成未探索地形」与「记录联机地形」默认关闭。开启生成后，单人主世界会将新区块写入存档，可能增加存档体积。")}</p>${arrow("technology.html", t("Inside the renderer", "查看渲染原理"))}`,
    ],
    [
      "help",
      t("Troubleshooting", "故障排查"),
      `<div class="download-faq">${faq.map(([q, a]) => `<details><summary>${q}</summary><p>${a}</p></details>`).join("")}</div><p>${t("When reporting an issue, include the mod and game versions, GPU, driver, steps to reproduce and the relevant log excerpt. Remove personal information before posting.", "反馈时请提供模组与游戏版本、显卡、驱动、复现步骤及相关日志片段。公开前请移除个人信息。")}</p>${arrow(repo + "/issues", t("Report an issue", "反馈问题"))}`,
    ],
  ];
  const docs = `${intro(`DOCUMENTATION / ${guideTag}`, t("Player guide", "玩家指南"), t(`Choose your platform for the Windows x64 bundle or the standalone Apple Silicon preview.`, `Windows x64 整合包与 Apple 芯片 Mac 预览版的安装方式不同，请按平台查看。`), arrow("#macos", t("Jump to Mac setup", "查看 Mac 安装步骤")))}
 <div class="manual shell"><nav aria-label="${t("On this page", "页内导航")}">${parts.map(([id, k], i) => `<a href="#${id}">0${i + 1}　${k}</a>`).join("")}${arrow(repo + "#readme", t("Project README", "项目说明"))}</nav><div>${parts.map(([id, k, v]) => `<section id="${id}"><h2>${k}</h2>${v}</section>`).join("")}</div></div>`;
  const { primary, others } = describe(release);
  const download = `<span id="windows" class="platform-anchor"></span><span id="macos" class="platform-anchor"></span>
 <section class="download shell">
 <div class="download-intro"><p class="eyebrow">GET VOXGLINT</p><h1>${t("Get VoxGlint", "下载 VoxGlint")}</h1>
 <nav class="platforms" aria-label="${t("Choose a platform", "选择平台")}"><a href="#windows" aria-controls="windows-panel">Windows</a><a href="#macos" aria-controls="mac-panel">macOS</a></nav>
 <p class="mac-copy">${mac.requirements}</p>
 <p class="windows-copy">${t("Download one Windows bundle for all five Minecraft versions. When upgrading, replace your Fabric JAR and import the new renderer ZIP in game.", "五个 Minecraft 版本共用一份 Windows 整合包。升级时请更换对应版本的 Fabric 模组，并在游戏内导入同一包里的渲染器 ZIP。")}</p>
 ${img("falls", "(max-width:760px) 95vw, 47vw", "download-image", true)}</div>
 ${mac.panel}<aside id="windows-panel" aria-label="${t("Release files", "发布文件")}"><div class="status-line"><span role="status" id="status">${t("Windows x64 · Stable release", "Windows x64 · 正式版")}</span></div>
 <div class="download-meta"><strong id="tag">${release.tag_name}</strong><span id="date">${release.published_at.slice(0, 10)} UTC</span></div>
 <a class="button" id="main-download" href="${primary?.browser_download_url || release.html_url}">${primary ? t("Download for Windows", "下载 Windows 版") : t("Open release on GitHub", "前往 GitHub 发布页")}</a>
 <span id="package">${primary ? primary.name + " · " + size(primary.size) : ""}</span>
 <div id="files">${others.map((a) => `<a href="${html(a.browser_download_url)}">${html(a.name)} · ${size(a.size)} ↓</a>`).join("")}</div>
 <details id="hash" ${primary?.digest ? "" : "hidden"}><summary>${t("Verify SHA-256", "核对 SHA-256")}</summary><code id="hash-value">${primary?.digest?.slice(7) || ""}</code>${arrow("docs.html#verify", t("How to verify", "校验方法"))}</details>
 <a id="notes" href="${release.html_url}">${t("Release notes", "版本说明")} ↗</a>
 <a href="${repo}/releases/latest">${t("Latest on GitHub", "前往 GitHub 查看最新版")} ↗</a>
 <p id="different" ${release.tag_name === guideTag ? "hidden" : ""}>${t(`This download differs from the ${guideTag} guide below. Check its release notes before installing.`, `本次下载与下方 ${guideTag} 指南对应的版本不同。请按下载版本的发布说明安装。`)}</p></aside></section>
 <section class="quick shell mac-quick"><div><p class="eyebrow">MACOS / ARM64</p><h2>${t("Start on Mac", "在 Mac 上启动")}</h2>${arrow("docs.html#macos", t("Read the Mac guide", "查看 Mac 安装指南"))}</div><div><p>${t("Extract the entire archive and install voxglint-0.33.0.jar as described in the README. Run Start.command and wait for the renderer window before starting Fabric 26.2.", "完整解压后，按包内 README 安装 voxglint-0.33.0.jar。先运行 Start.command，等渲染窗口打开后再启动 Fabric 26.2。")}</p></div></section>
 <section class="quick shell win-quick"><div><p class="eyebrow">WINDOWS / ${guideTag}</p><h2>${t("Before you install", "安装之前")}</h2><p>${requirements}</p>${arrow("docs.html#install", t("Windows installation guide", "查看 Windows 安装指南"))}</div><div>${table}</div></section>
 `;
  return { docs, download };
}
