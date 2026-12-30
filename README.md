# VoxGlint 官网

[English](https://liy-hub.github.io/VoxGlint/) · [中文](https://liy-hub.github.io/VoxGlint/zh/) · [渲染器项目](https://github.com/LIy-hub/VoxGlint/tree/main)

本分支独立维护官网。默认分支 main 用于渲染器，website 分支维护网站。自动发布方案见下方。

英文入口为 `index.html`，中文入口为 `zh/index.html`。两种语言各有首页、技术、画廊、文档和下载页。网站基于原版 HTML、CSS 和原生交互脚本扩展，构建时生成静态 HTML。

## 预览与构建

在当前目录使用 Node.js 22.18+ 或 24.2+，测试环境使用 24.15.0。构建和预览不依赖第三方包。

```powershell
npm run dev
```

打开 [中文首页](http://127.0.0.1:4173/zh/) 或 [英文首页](http://127.0.0.1:4173/)。本地预览和线上下载页使用同一份静态版本信息。端口占用时可用 PowerShell 设置 `$env:PORT=4180` 后启动。

## 发布与版本同步

[官网发布工作流](https://github.com/LIy-hub/VoxGlint/actions/workflows/voxglint-pages.yml) 由 main 分支维护。GitHub Pages 使用 Actions 部署，构建时检出 website 最新提交。website 分支里的 docs/ 保留可复现的静态副本，线上版本以部署产物为准。

- 发布、编辑、撤回或删除 Release 时重新获取最新稳定版。新版本的标签应基于包含官网工作流的提交。历史标签及用默认 GITHUB_TOKEN 创建的 Release 可能不会触发该事件。此时可从 main 手动运行工作流，或由发行流程发送类型为 `voxglint-release-published` 的 repository_dispatch。
- 只修改网站时，推送 website 后从 main 运行 `gh workflow run voxglint-pages.yml -R LIy-hub/VoxGlint --ref main`。检查部署状态、线上 `release.json` 与中英文下载页。
- `npm run sync` 使用 CI 的 `GITHUB_TOKEN` 读取公开 Release，校验字段；失败时停止并保留现有官网，不发失败产物。`npm run build` 输出双语静态 HTML 与 `dist/release.json`。自动部署使用官方 Pages artifact 流程；无需依赖 GITHUB_TOKEN 提交引发 Pages 重建。
- 本地手动更新：`npm run sync -- --gh`（需已登录 GitHub CLI），再 `npm run pages`。如未启用 Actions，可继续使用原有分支发布方式。建议 HTML、JS、CSS、版本 JSON 使用重验证；图片缓存一天。CSP 的 connect-src 可仅允许同源。

标志来自 [项目 branding](https://github.com/LIy-hub/VoxGlint/blob/main/branding/voxglint.svg)。更新时将 SVG 同步到 src/voxglint.svg，执行 `npm ci` 和 `npm run finish` 生成收藏图标与静态纸纹，再重新构建。

## 版本信息

下载页直接读取构建时嵌入的静态正式版本数据；`release.json` 同步输出到站点根目录，浏览器无需调用 GitHub API，也无本地版本缓存与访客限流提示。版本快照带正式发布日、实际附件名称、大小和校验值。符合 VoxGlint-版本-Windows-x64.zip 命名的整合包优先展示；未匹配则链接正式发布页并列出实际附件。仍保留最新版 GitHub 链接，以便用户在部署延时期间核对。

Windows 下载使用正式版快照，玩家指南对应 v0.33.0 的 Windows 整合包。下载页会在发布快照与指南版本不一致时提示用户查阅对应发布说明。更新指南时先核对各版 JAR 中的 Java 和 Fabric Loader 要求、整合包内的路径和游戏菜单，再更新 `src/guide.mjs` 的 `guideVersion`、版本表及 `src/pages.mjs` 中的技术说明。

## 文件与素材

- `src/pages.mjs`、`src/guide.mjs` 管理双语内容。`src/styles.css` 和 `src/interactions.js` 管理样式和交互。
- `src/github.js` 负责 Release 数据校验；`src/download.js` 是兼容旧缓存的空脚本。`release.json` 是公开字段快照。
- `src/reels.mjs` 管理首屏三段影片，`src/structures.mjs` 管理建筑巡览，`src/photos.mjs` 区分画廊、对比和其他页面用图。`scripts/media.mjs` 列出本地构建与 Pages 共用的媒体文件，避免把拍摄日志、临时转码或旧片带入站点。
- 使用 0.33.0 开发构建、Minecraft Java 26.4.1 和 UE 5.8.4，在 High 档开启硬件光追。首屏和建筑镜头均以 2560 × 1440、固定 60 Hz 时间步拍摄。网站以 60 fps 播放，不能据此推断游戏运行帧率。
- 主世界、下界、琥珀星仪各 450 帧，桌面输出 1920 × 1080，竖屏按主体位置独立裁出 720 × 1280。首张海报有 AVIF 和 WebP 两种格式，由浏览器选择。海底神殿、试炼大厅、远古城市、村庄各 360 帧，桌面 1920 × 1080，手机 1280 × 720。远古城市在临时世界里布置了额外灯光。琥珀星仪与画廊里的枫火晶庭是两个独立搭建的场景。
- 主页用 OnBay 第 84 帧与原版同机位对比，原版只通过 Fabric 辅助模组控制相机，未安装画质模组。画廊对比来自 OnMeanderStudy 第 1、2 帧，固定河湾视点，分别控制太阳高度和方向。画廊卡片只用独立的 1440p 照片。
- 普通构建使用现成媒体，不需要原始录制。重新编码时安装 FFmpeg 与 FFprobe，将 `CAPTURES` 指向包含 `shoot/`、`shoot3/` 和 `lightset3/` 的拍摄归档根目录，运行 `node scripts/captures.mjs`。指定素材名可单独重制，例如 `node scripts/captures.mjs monument wilds`。编码前检查帧数与原片尺寸，输出后完整解码计数。短片由独立剪辑流程维护。
- 两档短片均来自同一套 60 fps 实拍和剪辑，时长 48 秒。替换时一并更新 `media/cinema/voxglint-film.mp4`（1920 × 804）和 `media/cinema/voxglint-film-mobile.mp4`（1280 × 536），保持时间轴、音乐与署名一致。触屏手机和节省流量模式优先加载小文件，用户可以在播放栏切换。
- 构建会按文件内容为样式、脚本和短片生成版本参数。更新素材后运行 `npm run pages` 重新生成中英文页面，避免复用旧版浏览器缓存。

## 中英文字体

构建直接复制 `media/fonts/` 中的 WOFF2 和两份 OFL 许可。拉丁字、数字和标点由 Geist 可变字体提供。中文标题使用 Noto Sans SC 字重 635，首屏与其他章节各有一个不重复的字符子集，中文正文沿用系统字体。

中文一到三级标题有变化时，先运行 `npm run build`。在安装有 FontTools 4.69.1 和 Brotli 1.2.1 的 Python 环境中执行 `python scripts/subset-fonts.py <Geist可变字体路径> <NotoSansSC可变字体路径>`，再运行 `npm test`。字源为 Google Fonts 仓库中的 [Geist](https://github.com/google/fonts/tree/main/ofl/geist) 与 [Noto Sans SC](https://github.com/google/fonts/tree/main/ofl/notosanssc)。脚本会检查原字体摘要，更新源文件时应同时核对许可和字符覆盖情况。

## macOS 独立预览版

Mac 的标签、文件名、大小和 SHA-256 在 `src/mac.mjs` 中独立维护。更新前核对 GitHub 预览版的附件、同名 `.zip.sha256` 和包内 README。不要把 Mac 预览版写入正式版 `release.json`。下载和安装指南都支持 `#macos` 直达，Windows 下载入口为 `download.html#windows`。

## 浏览和动效

- 中英文页面的顶栏均可选择跟随系统、浅色或深色。默认由 CSS 跟随系统，手动偏好保存在本站的 `voxglint.theme`，切回跟随系统即清除。浏览器拒绝本地存储时，本页仍可手动切换。
- `src/appearance.mjs` 提供外观菜单、深色配色和首屏偏好读取脚本。构建时将深色配色合入主样式。预览服务器只允许匹配该内联脚本摘要的内容，修改该脚本后需重启预览服务器。
- 首页通过浏览器的滚动时间线让首屏背景略慢于文字移动。浏览器不支持时保留普通滚动。新进入视口的标题和画面由 IntersectionObserver 触发一次过渡，默认直接显示内容。切换到「减少动态效果」会终止入场动画。
- 渲染架构图依次呈现放置火把、同步数据和光照结果，支持手动重播。建筑巡览进入视口后再播放，暂停、切换标签页或打开短片时停止。启用减少动态效果或节省流量后，保留静帧，手动点击才播放。
- 首页首屏、画面特性和建筑巡览均支持横向滑动。新场景图片加载期间垫着上一个画面，加载成功后交叉淡入，纵向手势仍交给浏览器。安装指南目录随当前章节更新。
- 校验时包括脚本延迟、快速回滚、图片响应乱序、触屏换景与系统减少动态效果。整片网络播放的流畅度还取决于设备和带宽。

## 自动化测试

```powershell
npm ci
node node_modules/playwright/cli.js install chromium webkit firefox
$env:BROWSERS='chromium,webkit,firefox'
npm test
```

默认仅执行 Chromium。测试涵盖链接、图片、菜单、滑杆、画廊、下载状态、减少动态效果偏好、手机横竖屏、脚本延迟加载，以及短片播放和清晰度切换。
