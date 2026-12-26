# UE 5.8.4 本地补丁

基线为 5.8.4-release 源码包，Build.version 的 Changelist 为 0，CompatibleChangelist 为 55116800。脚本使用本地 UE 源码生成差异文件。请勿提交生成的 UE 源码或完整差异文件。

Windows 优先使用 `-EngineRoot`，其次使用 `UE_ROOT`。没有显式路径时，先查找下列源码目录，最后查找 Epic 启动器登记的位置和默认安装目录。显式路径无效或源码校验失败时停止，避免误用另一个引擎。安装版会给出降级提示，跳过本页补丁并沿用玻璃光函数和普通矩形灯。缺少 GI 私有接口时使用软件 Lumen 或光栅预设。

把 UE 源码目录命名为 UnrealEngine-5.8.4-release。Windows 可放在 VoxGlint 同级、用户 Downloads、D 盘或 C 盘根目录。安装 Git for Windows 和 UE 所需的 C++ 工具链后，在项目根目录运行 `./Start-Bridge.ps1`。也可用 `-EngineRoot` 指定路径。Mac 默认使用用户 Downloads 下的源码，运行 `./Start-Bridge-Mac.sh`。两端都支持 UE_ROOT，指向包含 Engine 的目录。

源码引擎的 Windows 启动流程每次都调用 UBT 检查 ShaderCompileWorker、UnrealEditor 和 MinecraftUEViewerEditor，即使已有 exe 也能增量重建。首次缺少引擎依赖时会运行 GitDependencies 下载。`Package-Renderer.ps1` 还会编译 UnrealPak，再运行 UAT 的 Win64 Shipping 构建及烘焙。仅归档符号的 `-ArchiveSymbols -SkipBuildCook` 保持跳过构建。

两端共用四组补丁，覆盖染色透射、Lumen 卡片剔除、分布式矩形灯和纯发光卡片优化。生成前后分别核对 SHA-256，支持 LF 与 CRLF。所有待打补丁通过预检后才写入源码。已匹配的补丁组不会更改文件时间。版本或校验不匹配时保留本地修改并停止。仅需打补丁时，在 Bash 中执行 `bash ue-renderer/EnginePatches/Apply.sh "$UE_ROOT"`。回退时同步还原项目代码和对应 SHA-256 清单中的引擎文件。

`ApplyMetalTiming.sh` 与 `PrepareMetalProbes.sh` 仅供 Mac 分析 GPU 开销。Windows 的默认启动和打包流程均不会调用它们。

## 验证

在仓库根目录执行 `python tools/test_engine_patches.py <干净的源码目录或发行版.zip>`。需要 Python 3、PowerShell 和 Git Bash，macOS 可使用 Bash 和 pwsh。脚本只复制清单内的源码及版本文件到临时目录，核对新旧哈希、CRLF、重复安装、冲突保护和部分补丁组恢复。它会运行实际的启动与打包脚本，用记录命令的替身检查编译、打包和失败退出顺序。首次运行 GitDependencies 的替身测试仅支持 POSIX。要验收 Win64，仍需在 Windows 执行以下命令，检查 `MinecraftUEViewerEditor` 的编译结果、D3D12 世界画面和 Shipping 包。

```powershell
$env:UE_ROOT = 'D:\UnrealEngine-5.8.4-release'
.\Start-Bridge.ps1 -BridgeQuality High -BridgeNoHardwareRayTracing
# 退出游戏后再打包，输出目录须为新目录
.\Package-Renderer.ps1 -OutputDirectory .\dist\source-win64
```

每个场景在渲染线程注册一个 RGBA32F 纹理，宽度 512。每节点三个 texel，依次存储最小点和逃逸索引、最大点和类型、以 2 为底的消光系数或网格偏移。负系数表示对应通道完全不透光。场景销毁前传空指针注销。平面网格每格一个单位，沿轴最多 16 格。

## 密集发光面

`mcue.BlockLights.MergeRects 1` 启用区段内共面发光面的 Rect Light 合并。`r.LumenScene.DirectLighting.OrientedRectCardCull 1` 启用 Surface Cache 的定向矩形包围盒筛选。补丁版默认启用两项，可分别设为 0 对照。合并面使用独立的剔除范围，并通过面积采样保留原灯的局部衰减。分布式 Rect Light 和 Lumen 补丁通过同一个 `Apply.sh` 校验并安装，按 tile 复用候选筛选所用的几何边界。

`ue-renderer/Scripts/validate_dense_light_rects.py` 使用固定曝光与机位回放、抓图，并记录稳态及连续编辑时的 GPU 统计。
