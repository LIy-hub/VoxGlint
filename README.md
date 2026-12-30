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

玩家指南对应 v0.33.0 的 Windows 整合包。下载页会在发布快照与指南版本不一致时提示用户查阅对应发布说明。更新指南时先核对各版 JAR 中的 Java 和 Fabric Loader 要求、整合包内的路径和游戏菜单，再更新 `src/guide.mjs` 的 `guideVersion`、版本表及 `src/pages.mjs` 中的技术说明。

## 文件与素材

- `src/pages.mjs`、`src/guide.mjs` 管理双语内容。`src/styles.css` 和 `src/interactions.js` 管理样式和交互。
- `src/github.js` 负责 Release 数据校验；`src/download.js` 是兼容旧缓存的空脚本。`release.json` 是公开字段快照。
- 官网镜头、画廊与对比图由 `src/cinema.mjs`、`src/photos.mjs` 管理。构建直接使用 `media/cinema` 和 0.33.0 的 Pool、Sea 两组 WebP。旧图仅作历史源文件保留。
- 基于 0.33.0 开发构建、Minecraft 26.4.1 与 UE 5.8.4 录制，采用固定时间步和硬件光追，视频播放帧率不代表实测性能。主页用 OnBay 第 84 帧与原版渲染同机位对比，原版通过 Fabric 辅助模组控制相机，未装画质模组。画廊将 OnBay 与 OnDawn 的同轨迹画面对比。
- 原始录制不随仓库分发。重制时安装 FFmpeg，配置 CAPTURES 指向相机轨迹实拍目录，运行 `node scripts/captures.mjs`。短片为独立剪辑。
- 两档短片均来自同一套 60 fps 实拍和剪辑，时长 48 秒。替换时一并更新 `media/cinema/voxglint-film.mp4`（1920 × 804）和 `media/cinema/voxglint-film-mobile.mp4`（1280 × 536），保持时间轴、音乐与署名一致。触屏手机和节省流量模式优先加载小文件，用户可以在播放栏切换。
- 构建会按文件内容为样式、脚本和短片生成版本参数。更新素材后运行 `npm run pages` 重新生成中英文页面，避免复用旧版浏览器缓存。

## 浏览和动效

- 首页通过浏览器的滚动时间线让首屏背景略慢于文字移动。浏览器不支持时保留普通滚动。新进入视口的标题和画面由 IntersectionObserver 触发一次过渡，默认直接显示内容。切换到「减少动态效果」会终止入场动画。
- 首页首屏和画面特性均支持横向滑动。新场景图片加载期间垫着上一个画面，加载成功后交叉淡入，纵向手势仍交给浏览器。安装指南目录随当前章节更新。
- 校验时包括脚本延迟、快速回滚、图片响应乱序、触屏换景与系统减少动态效果。整片网络播放的流畅度还取决于设备和带宽。

## 自动化测试

```powershell
npm ci
node node_modules/playwright/cli.js install chromium webkit firefox
$env:BROWSERS='chromium,webkit,firefox'
npm test
```

默认仅执行 Chromium。测试涵盖链接、图片、菜单、滑杆、画廊、下载状态、减少动态效果偏好、手机横竖屏、脚本延迟加载，以及短片播放和清晰度切换。
