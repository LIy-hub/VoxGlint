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
const guideTag = "v0.32.0";
export function guide({ t, intro, release, arrow, img }) {
  const table = `<table><caption>${t("v0.32.0 · Select one JAR per instance", "v0.32.0 · 每个实例只选一个 JAR")}</caption><thead><tr><th scope="col">Minecraft</th><th scope="col">Java</th><th scope="col">Fabric Loader</th><th scope="col">JAR</th></tr></thead><tbody>${versions.map(([mc, java, loader]) => `<tr><th scope="row">${mc}</th><td>${java}</td><td>${loader}+</td><td><code>Fabric/${mc}/voxglint-${mc === "26.2" ? "" : "mc" + mc + "-"}0.32.0.jar</code></td></tr>`).join("")}</tbody></table>`;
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
        "Verify the download first. Extract <code>VoxGlint-v0.32.0-Windows-x64.zip</code>. Keep the renderer ZIP inside it intact. The GitHub source archives do not contain the packaged renderer.",
        "先校验下载文件，再解压 <code>VoxGlint-v0.32.0-Windows-x64.zip</code>。保留里面的渲染器 ZIP，不要再解压。GitHub 自动生成的源码压缩包不含成品渲染器。",
      ),
    ],
    [
      t("Install one Fabric mod", "安装一个 Fabric 模组"),
      t(
        "Move older VoxGlint JARs out of <code>mods/</code>. Copy only the JAR matching your Minecraft version from <code>Fabric/</code> into <code>mods/</code>.",
        "移出 <code>mods/</code> 内的旧 VoxGlint。在 <code>Fabric/</code> 下找到对应 Minecraft 版本，仅复制该版本的主 JAR 到 <code>mods/</code>。",
      ),
    ],
    [
      t("Import the inner ZIP", "导入内层渲染器"),
      t(
        "Launch Fabric. On the title screen, open VoxGlint Renderer → Import offline ZIP. Select <code>VoxGlint-Renderer-v0.32.0-Windows-x64.zip</code>. Restart after installation. Keep Minecraft in the foreground as the renderer connects.",
        "启动 Fabric。在标题页打开「VoxGlint 渲染器… → 导入离线 ZIP」，选择 <code>VoxGlint-Renderer-v0.32.0-Windows-x64.zip</code>。安装后重启，连接时让 Minecraft 窗口保持在前台。",
      ),
    ],
  ];
  const install = `<ol class="install-steps">${steps.map(([k, v], i) => `<li><strong>0${i + 1}　/　${k}</strong><p>${v}</p></li>`).join("")}</ol>`;
  const faq = [
    [
      t("The renderer never takes over.", "渲染器没有接管画面怎么办？"),
      t(
        "Finish Minecraft’s first-run accessibility setup, then return the window to the foreground. Check <code>logs/latest.log</code> and <code>/voxglint status</code>. Remove an obsolete <code>-Dminecraftue.renderer.directory</code> argument if it points to an old installation.",
        "先完成 Minecraft 首次启动的辅助功能引导，再将窗口切回前台。查看 <code>logs/latest.log</code> 和 <code>/voxglint status</code>。如果 <code>-Dminecraftue.renderer.directory</code> 仍指向旧版目录，移除这条启动参数。",
      ),
    ],
    [
      t("Which ZIP should I import?", "导入 ZIP 时提示版本不匹配怎么办？"),
      t(
        "Choose the inner archive whose name starts with VoxGlint-Renderer. Update the mod and renderer together, even if you previously installed a development build labeled 0.32.0.",
        "选择文件名以 VoxGlint-Renderer 开头的内层 ZIP。同时更新模组和渲染器，即使用过同名的 0.32.0 开发版也要重新导入。",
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
      t("Do I need an RTX card?", "需要 RTX 显卡吗？"),
      t(
        "Software Lumen, voxel DDA and raster modes do not require hardware ray tracing. The DX12 and Shader Model 6 requirements still apply. Frame rate depends on scene, resolution and hardware.",
        "软件 Lumen、体素 DDA 和光栅模式无需硬件光追，仍需满足 DX12 与 Shader Model 6 要求。帧率取决于场景、分辨率和硬件。",
      ),
    ],
    [
      t("Is there a Mac download?", "有 Mac 版下载吗？"),
      t(
        "The v0.32.0 player bundle targets Windows x64. The repository describes a separate developer build for Apple Silicon.",
        "v0.32.0 玩家整合包面向 Windows x64。代码仓库另有 Apple Silicon 开发构建说明。",
      ),
    ],
  ];
  const parts = [
    [
      "install",
      t("Installation", "安装指南"),
      `<p>${requirements}</p>${install}${arrow("download.html", t("Get VoxGlint", "下载 VoxGlint"))}`,
    ],
    ["versions", t("Version matrix", "版本对照"), table],
    [
      "verify",
      t("Verify the archive", "校验下载文件"),
      `<p>${t("Open PowerShell in the download folder and run the following command. Compare every digit of the hash with SHA256SUMS.txt from the same GitHub release. If they differ, discard the ZIP and download it again.", "在下载目录中打开 PowerShell 并执行下方命令。将结果与同一发布页的 SHA256SUMS.txt 逐位比对。如果不一致，请弃用该 ZIP 并重新下载。")}</p><pre><code>Get-FileHash .\VoxGlint-v0.32.0-Windows-x64.zip -Algorithm SHA256</code></pre>${arrow(repo + "/releases/tag/" + guideTag, t("v0.32.0 files and checksums", "v0.32.0 文件与校验值"))}`,
    ],
    [
      "settings",
      t("Rendering settings", "渲染设置"),
      `<p>${t("Open Options → Video Settings → VoxGlint Render Settings. With Sodium, look in the upper right of Video Settings.", "打开「选项 → 视频设置 → VoxGlint 渲染设置…」。安装 Sodium 时，入口位于视频设置右上角。")}</p>
 <p>${t("Select Software Ray Tracing under Overview &amp; Display. Keep global illumination on. Under Lighting &amp; Shadows, switch the software method from Lumen to Voxel DDA. Right-click the option to restore Lumen.", "在「概览与显示 → 渲染模式」选择「软件光追」，保持全局光照开启。在「光照与阴影 → 软件光追方式」从 Lumen 切换至体素 DDA。右键该项即可恢复软件 Lumen。")}</p>
 <p>${t("For a lighter starting point, try High Raster. For distant terrain, both unexplored chunk generation and multiplayer recording start disabled. Enabling generation writes chunks to the single-player Overworld save and may increase its size.", "想降低负载，可以先试「纯光栅高」。远景的「生成未探索地形」与「记录联机地形」默认关闭。开启生成后，单人主世界会将新区块写入存档，可能增加存档体积。")}</p>${arrow("technology.html", t("Inside the renderer", "查看渲染原理"))}`,
    ],
    [
      "help",
      t("Troubleshooting", "故障排查"),
      `<div class="download-faq">${faq.map(([q, a]) => `<details><summary>${q}</summary><p>${a}</p></details>`).join("")}</div><p>${t("When reporting an issue, include the mod and game versions, GPU, driver, steps to reproduce and the relevant log excerpt. Remove personal information before posting.", "反馈时请提供模组与游戏版本、显卡、驱动、复现步骤及相关日志片段。公开前请移除个人信息。")}</p>${arrow(repo + "/issues", t("Report an issue", "反馈问题"))}`,
    ],
  ];
  const docs = `${intro("DOCUMENTATION / v0.32.0", t("Player guide.", "玩家指南。"), t("These instructions cover the v0.32.0 Windows bundle. For a different build, follow its own release notes.", "本文适用于 v0.32.0 Windows 整合包。安装其他版本请以对应版本的发布说明为准。"), arrow(repo + "/releases", t("All releases", "全部版本")))}
 <div class="manual shell"><nav aria-label="${t("On this page", "页内导航")}">${parts.map(([id, k], i) => `<a href="#${id}">0${i + 1}　${k}</a>`).join("")}${arrow(repo + "#readme", t("Project README", "项目说明"))}</nav><div>${parts.map(([id, k, v]) => `<section id="${id}"><h2>${k}</h2>${v}</section>`).join("")}</div></div>`;
  const { primary, others } = describe(release);
  const download = `<section class="download shell">
 <div class="download-intro"><p class="eyebrow">GET VOXGLINT</p><h1>${t("See your world<br>in a new light.", "让光照进<br>你的世界。")}</h1>
 <p>${t("Get the official files from GitHub Releases. Always pair the Fabric mod with the renderer from the same release.", "从 GitHub Releases 获取官方文件。请使用同一版本的 Fabric 模组和渲染器。")}</p>
 ${img("boat", "(max-width:760px) 95vw, 47vw", "download-image", true)}</div>
 <aside aria-label="${t("Release files", "发布文件")}"><div class="status-line"><span role="status" id="status">${t("Saved release", "已保存的版本")}</span><button hidden id="retry" type="button">${t("Refresh", "刷新")}</button></div>
 <div class="download-meta"><strong id="tag">${release.tag_name}</strong><span id="date">${release.published_at.slice(0, 10)} UTC</span></div>
 <a class="button" id="main-download" href="${primary?.browser_download_url || release.html_url}">${primary ? t("Download for Windows", "下载 Windows 版") : t("Open release on GitHub", "前往 GitHub 发布页")}</a>
 <span id="package">${primary ? primary.name + " · " + size(primary.size) : ""}</span>
 <div id="files">${others.map((a) => `<a href="${html(a.browser_download_url)}">${html(a.name)} · ${size(a.size)} ↓</a>`).join("")}</div>
 <details id="hash" ${primary?.digest ? "" : "hidden"}><summary>${t("Verify SHA-256", "核对 SHA-256")}</summary><code id="hash-value">${primary?.digest?.slice(7) || ""}</code>${arrow("docs.html#verify", t("How to verify", "校验方法"))}</details>
 <a id="notes" href="${release.html_url}">${t("Release notes", "版本说明")} ↗</a>
 <a href="${repo}/releases/latest">${t("Latest on GitHub", "前往 GitHub 查看最新版")} ↗</a>
 <p id="different" ${release.tag_name === guideTag ? "hidden" : ""}>${t("This release differs from the v0.32.0 guide below. Use its release notes for requirements and installation.", "当前发布版本与下方 v0.32.0 指南不同。请查阅当前版本说明中的要求与安装方法。")}</p></aside></section>
 <section class="quick shell"><div><p class="eyebrow">WINDOWS / v0.32.0</p><h2>${t("Before you install.", "安装之前。")}</h2><p>${requirements}</p>${arrow("docs.html", t("Read the installation guide", "查看安装指南"))}</div><div>${table}</div></section>
 <script type="application/json" id="snapshot" data-api="">${JSON.stringify(release).replaceAll("<", "\\u003c")}</script>`;
  return { docs, download };
}
