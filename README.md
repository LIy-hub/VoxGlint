# VoxGlint 官网

[English](https://liy-hub.github.io/VoxGlint/) · [中文](https://liy-hub.github.io/VoxGlint/zh/) · [渲染器项目](https://github.com/LIy-hub/VoxGlint/tree/main)

本分支独立维护官网。GitHub Pages 从 website 分支的 docs/ 发布，默认分支 main 用于渲染器。

英文入口为 `index.html`，中文入口为 `zh/index.html`。两种语言各有首页、技术、画廊、文档和下载页。网站基于原版 HTML、CSS 和原生交互脚本扩展，构建时生成静态 HTML。

## 预览与构建

在当前目录使用 Node.js 22.18+ 或 24.2+，测试环境使用 24.15.0。构建和预览不依赖第三方包。

```powershell
npm run dev
```

打开 [中文首页](http://127.0.0.1:4173/zh/) 或 [英文首页](http://127.0.0.1:4173/)。浏览器通过 HTTP(S) 加载 JavaScript 模块。直接双击 HTML 只能使用静态下载信息。端口占用时可用 PowerShell 设置 `$env:PORT=4180` 后启动。

已登录 GitHub CLI 的机器可执行 `node server.mjs --gh` 预览当前 dist。它只监听回环地址，使用 gh 访问固定公开仓库，每五分钟最多向 GitHub 查询一次，失败后间隔 30 秒再试。这个可选模式只返回版本和公开附件信息，不在网页中传递凭据。

## 发布

1. 需要更新内置快照时运行 `npm run sync`，或在已登录 GitHub CLI 的环境中运行 `npm run sync -- --gh`。同步脚本支持构建环境变量 `GITHUB_TOKEN`，不会写出令牌。同步失败以非零状态结束，保留原快照。
2. 运行 `npm run pages` 生成 dist/ 并校验、复制到 docs/。检查 git diff，将源码及 docs/ 一起提交到 website 分支，GitHub Pages 自动部署。不要手工编辑生成文件。使用静态托管，不需要 SPA 重写。默认文件为 index.html，启用 HTTPS，正确提供 JavaScript 模块和 WebP MIME 类型。可开启 Brotli/Gzip。建议 HTML、JS、CSS 每次重验证，图片缓存一天。若设置 CSP，connect-src 放行自身及 https://api.github.com。
3. 更换部署域名时同步修改 src/pages.mjs 的 canonical 与社交预览地址及相关测试。在目标域名实测首页、语言切换、画廊、下载链接、跨域 API 和移动端。不要把开发服务器作为公网服务。

标志来自 [项目 branding](https://github.com/LIy-hub/VoxGlint/blob/main/branding/voxglint.svg)。更新时将 SVG 同步到 src/voxglint.svg，执行 `npm ci` 和 `npm run finish` 生成收藏图标与静态纸纹，再重新构建。

## 版本信息

下载页访问 [GitHub Releases](https://github.com/LIy-hub/VoxGlint/releases/latest) 的 latest API，校验仓库、版本、附件链接与上传状态。成功结果在本机缓存 15 分钟，可手动刷新。限流、断网或无效返回时显示已保存版本，并保留官方最新版入口。附件以 API 为准。符合 VoxGlint-版本-Windows-x64.zip 命名的整合包优先展示，其他命名或多文件发布仍列出实际附件。

文档对应 v0.32.0 的已验证版本矩阵。新版本发布后，下载页会提示以新版说明为准。升级指南时需要人工核对 Java、Fabric、文件路径与设置，更新 src/guide.mjs、src/download.js 及技术页相关表述。

## 文件与素材

- `src/pages.mjs`、`src/guide.mjs` 管理双语内容。`src/styles.css` 和 `src/interactions.js` 管理样式和交互。
- `src/github.js`、`src/download.js` 处理 Release 数据与状态。`release.json` 是公开字段快照。
- `src/photos.mjs` 管理实机截图、分类和图注。`sources.json` 记录原图文件名、尺寸与 SHA-256。`media/` 是可直接重建站点的 WebP 文件。勿直接修改生成目录。
- 若要从原始文件重新编码，先运行 `npm ci`，设置环境变量 SHOTS 与 PROMO 指向 Shot 1227 和项目 promo/assets，运行 `npm run images` 再构建。仅缩放、转码，不对比调色。原始照片不随部署包分发。
- 西湾使用项目 `wb_vanilla_1080p.jpg` 和 `wb_rt_1080p.jpg`，同机位来源见原项目 `promo/curseforge/plates.html` 的 plate-compare。原版图左下有原素材自带的淡字。首页有文字可读性渐变和自适应裁切，画廊底部提供完整画幅。两图的天空条件和光照不同，不可据此量化某一项效果。没有把 Shot 1227 的 06 和 07 当成原版与渲染器对照。

## 自动化测试

```powershell
npm ci
node node_modules/playwright/cli.js install chromium webkit firefox
$env:BROWSERS='chromium,webkit,firefox'
npm test
```

默认仅执行 Chromium。测试涵盖链接、图片、菜单、滑杆、画廊、下载状态以及减少动态效果偏好。
