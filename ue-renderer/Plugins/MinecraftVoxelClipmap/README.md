# Minecraft Voxel Clipmap

## DX12 静态渲染

在 UE5.8 Win64 的 DX12/SM6 场景中生成 `AVoxelClipmapActor`，在 GameThread 调用 `SetVoxelSource(OfflineSnapshot)`。Actor 默认跟随首位玩家的 Camera Manager，也能通过 `CameraTarget` 跟随指定相机 Actor 的位置。相机与已提交中心在任一水平轴相差至少 4 个区块时请求新布局。传入空数据源停止流送并卸载瓦片。

```cpp
AVoxelClipmapActor* Clipmap = World->SpawnActor<AVoxelClipmapActor>();
Clipmap->SetVoxelSource(OfflineSnapshot);
```

网格数组以移动方式交给渲染命令。DX12 RHI 从原数组初始化静态顶点缓冲。单通道最多有 65,536 个顶点时，上传压紧为 16 位索引，否则保留 32 位。自定义 Vertex Factory 按 8 字节步长取数，依据 GPU Scene 里的瓦片变换得到大世界坐标。深度预通道和阴影深度通道仅读取第一个字。

每个非空瓦片拥有独立的场景代理和包围盒，`DrawStaticElements` 注册静态批次，由 UE 负责视锥和 HZB 剔除。本工程在 `DefaultEngine.ini` 启用 `r.HZBOcclusion=1`。首批瓦片按距离逐步显示。后续布局按网格键和网格内容复用瓦片，分帧注册替换瓦片，统一切换可见性并分批卸载旧瓦片。默认每个实例每帧提交 6 个瓦片，进程内最多 8 个。`mcue.Clipmap.UploadKiBPerFrame` 默认限制每帧 768 KiB 的顶点和索引上传。单个超预算瓦片可以独占一帧，渲染线程未处理完上一批时暂停提交。

主世界固体材质使用解包的线性顶点色。半球补光由 Sky Atmosphere 的散射亮度和太阳高度决定，体素 AO 环境权重下限为 0.30。LOD0 和 LOD1 保留按像素覆盖范围衰减的 32 cm 世界空间微噪点及宽高光。LOD2 及更远只计算低频环境光和太阳漫反射。

主世界近水保留波纹、大气反射和 3.6 m 范围内的浅岸透底。按瓦片最近边界计算的保守三维距离达到约 48 区块时，水面采用写入深度的 Unlit Masked 材质。`mcue.Clipmap.FarWater3D 0` 可按水平距离检查材质切换。远水计算单层天空反射和 Fresnel，省去浅岸深度读取和半透明混合。

固体与水体从已提交布局半径的 78% 开始淡出，在半径边缘完全消失。主世界还在与请求外缘连通的存档缺失区块周围生成 8 区块的距离场。实时覆盖区与渐隐边缘的固体使用 Masked，完全覆盖的内部瓦片使用 Opaque。水面反射随覆盖率降向地平线，渐隐的固体和远水使用时间抖动遮罩，近水使用覆盖率。建议用 TAA 或 TSR，并开启 `r.SupportSkyAtmosphereAffectsHeightFog`，以场景大气决定背景雾色。

自定义材质需启用 Static Mesh 用法并使用固定顶点位置。固体使用 Opaque，外缘使用 Masked，近水使用 Unlit Translucent，远水使用 Unlit Masked。替换固体或近水时可指定配套的外缘材质或远水材质。UV0 提供归一化 AO 和 SkyLight，UV1 提供粗糙度和水标记，UV2 提供发光和裙边标记。瓦片停用光追、距离场和 Lumen 间接照明贡献。`bCastLod0DynamicShadows` 可为 LOD0 固体开启动态投影，默认关闭。

控制台运行 `mcue.Clipmap.Stats` 查看当前世界的活跃瓦片数、总三角形数、几何缓冲显存以及分帧上传峰值。几何显存包括已提交、待切换、待退役的顶点和索引缓冲字节，驱动分配对齐、临时上传堆、材质与公用渲染目标由各自的 RHI 统计记录。

项目主工程已启用插件并将默认材质加入 Cook。常规 CPU 网格接口继续兼容原有调用。

## 真存档与实时桥接

Minecraft 单人游戏打开世界后，Fabric 通过回环桥接发送真实存档目录与维度。主世界默认启用自动加载，UE 围绕玩家相机读取该存档的已探索区块。在没有桥接路径的会话中，可在 UE 命令行传入 `-ClipmapSave="<世界目录>"`。参数也可填默认 `.minecraft/saves` 内的存档目录名。显式使用 `-ClipmapAutoSave` 时，会选择目标维度有效区域文件最多的本地存档。可用 `MCUE_MINECRAFT_HOME` 指定其他启动器的实例目录。外部服务器的远景应使用同一世界的存档副本。

近景以 UE 已提交的实时网格判断区块是否绘制。固体深度、固体表面和半透明水体读取同一张区块掩码。预算分帧卸载时，掩码保留到该列最后一个网格移除。坐标直接使用 Minecraft 方块坐标，换算为 UE 的南、西、上轴以及 100 cm 方块。世界或维度代次变更会取消旧工作、卸载瓦片和清空掩码。

在「视频设置 → VoxGlint → 远景地形」调整显示、自动加载、半径、加载负载和画质。游戏内可按 `Ctrl+Shift+F9` 或在聊天输入 `/voxglint far` 打开此页。半径默认 128，范围为 32–512 区块，步进 16，快捷档为 64、128、256、512。实例设置保存到游戏目录的 `minecraftue-clipmap.json`。加载负载的三档解析并发为 1、2、4，每帧上传预算为 2、6、8 个瓦片和 256、768、1536 KiB。

UE 使用 `mcue.Clipmap.Enabled`、`mcue.Clipmap.AutoLoad`、`mcue.Clipmap.Radius`、`mcue.Clipmap.LoadBudget`、`mcue.Clipmap.Quality`、`mcue.Clipmap.CustomDensityPercent`、`mcue.Clipmap.CustomMaxVoxelSize`。稳定 275 毫秒后应用设置并异步写入 UE 生成的配置目录中的 `VoxGlintClipmap.ini`。显式 `-ClipmapRadius` 在当前进程优先，Minecraft 半径设置仍会保存。可用 `-BridgeNoClipmap` 跳过实时桥接的离线加载。

实时布局都受候选瓦片上限与实测缓冲预算约束。旧布局、准备中的几何和待退役缓冲均计入上传前的容量判断。大半径高精度同时降低解析与上传上限。超过内存预算时逐步降低有效细节，仍超限时缩小有效半径。实际采用的配置记录在 `Clipmap memory limit` 日志。

## 网格构建

启用 `MinecraftVoxelClipmap` 插件后，在 GameThread 调用 `IMinecraftVoxelClipmapModule::Get().BuildAsync(CenterChunk, Source)`。`CenterChunk` 使用 Minecraft 的区块 X/Z 坐标。轮询返回值的 `IsReady()` 后用 `Consume()` 移走结果。模块在一个低优先级后台工作线程上完成取数、排布、降采样和网格构建。

数据源实现 `IVoxelSource::Visit`。每次调用读取一个水平瓦片范围和 `Y ∈ [-64, 320)`，提供 Minecraft 方块坐标、LinearRGBA、粗糙度、发光、SkyLight、遮光属性和水固标记。真存档数据源在网格工作线程读取 1 格表面缓存。

默认五级水平环的目标半径依次为 8、16、32、64、128 区块。实时桥接主世界的均衡目标为 16、32、40、64、128 区块，内圈继续使用单方块采样。画质倍率调整细环的范围，最大体素大小限制最外环精度。内环的外缘对齐到下一级瓦片网格，相邻级别间始终留出至少一列瓦片。最外环也保持网格对齐，超出请求半径的格子留空。各瓦片网格均为 32³，`FTileKey` 使用世界对齐网格坐标。随相机移动和设置更新优先复用仍有效的 Anvil 缓存与驻留瓦片。混合格分别累计固体和水的线性颜色，固水共有面归固体，水网格保留朝空气的面。

不同 LOD 的共有面按较细的网格采样。贪心合并后，长边在同线的面顶点处切分，使相邻瓦片的几何边精确配对。每个瓦片复用两字完全相同的顶点。固体裙边覆盖两侧同高的可见顶边，向下延伸一个所属瓦片体素。水面共边依靠几何配对，真实高差由侧面覆盖，避免半透明裙边重复混合。`SurfaceIndexCount` 标出每个通道的基础面索引范围，后面的索引为裙边。

每个顶点 8 字节，索引为 32 位相对顶点编号。顶点位置按 `Origin + DecodePositionInHalfVoxels(Word0) * GetVoxelSize() / 2` 转换到 Minecraft 方块世界坐标。`Word0` 高位包含三个半格标记和一个裙边标记。`Word1` 的低 24 位为依次从低到高排列的线性 R/G/B 字节，接着是 5 位粗糙度和水、遮光、发光标记位。法线和绕序使用 Minecraft 的 X/Y/Z 坐标系，Y 向上。

## 验证

在 UE 编辑器执行 `Automation RunTests MinecraftVoxelClipmap` 验证阶段 2 的完整覆盖、缓冲区布局、接缝和固水面归属。满半径用例使用偏移后的负区块坐标和程序生成的海陆起伏地形。

独立 DX12 游戏进程执行 `Automation RunTests MinecraftVoxelClipmap.RenderFlight`。在本工程可以用以下参数进入独立测试场景。

```powershell
& $UnrealEditor $ProjectPath '/Engine/Maps/Entry?game=/Script/Engine.GameModeBase' -game -d3d12 -sm6 -RenderOffscreen `
  '-ini:Engine:[/Script/Engine.Engine]:GameViewportClientClassName=/Script/Engine.GameViewportClient' `
  '-ExecCmds=r.EyeAdaptationQuality 0,Automation RunTests MinecraftVoxelClipmap.RenderFlight' `
  '-TestExit=Automation Test Queue Empty'
```

飞行测试从 128 区块半径的离线地形出发，以每秒 192 方块飞行 18 秒。用例断言流送切换、复用、退役、上传峰值、截图中的地形覆盖和场景移除后的资源回收。默认保存到 `Saved/ClipmapFlight`，用 `-ClipmapEvidence=<目录>` 改写输出位置。若只采性能，传入 `-ClipmapProfileOnly` 跳过截图读回。CSV 的 `Exclusive/RenderThread/InitViews_Scene` 和 `Exclusive/RenderThread/RenderBasePass` 对应渲染线程上的实测作用域。

`Scripts/Run-ClipmapQuality.ps1 -OutputDirectory <新目录>` 在原生 2560×1440、DX12、关闭 Lumen 的独立进程采集白天、黄昏和高空俯瞰。`-OfflineBudget` 停用这套离线材质用不到的 SSAO 和半透明灯光体积。每个固定镜头先预热，再按显示、隐藏、隐藏、显示的顺序记录相同镜头下的 GPU 时间。输出无覆盖层截图、`stat gpu` 截图、单帧 `ProfileGPU` 明细、带帧分组的 GPU CSV 和 Unreal Insights GPU trace。用相同镜头下显示与隐藏的 GPU 时间差估算离线地形开销。截图和覆盖层采集位于统计窗口之外。

离线验收可传 `-RealSave -SaveDirectory <世界目录> -Radius 128`。未指定路径时，脚本选择默认存档目录中区域文件最多的世界，并从有区块记录的密集地带自动选点。默认输出到 `Saved/ClipmapQuality/RealSave`。实时版开发构建传 `-ClipmapIntegratedEvidence=<目录>` 和 `-ExecCmds="mcue.Clipmap.Enabled 1"`，设置每个相机姿态后依次写入 `clipmap-view.txt` 的 `day`、`sunset`、`aerial`，每个镜头完成后写出同名 `.done`。两种采样的 `gpu.csv` 均可用 `Scripts/summarize_clipmap_gpu.py` 汇总 P95 和峰值。

重建四份材质资产时，用完成编译的 Editor 目标执行 Python commandlet。参数 `-ClipmapEditMaterials` 用于将材质图加载延后至 Python 脚本运行时。

```powershell
& $UnrealEditorCmd $ProjectPath -run=pythonscript "-script=$ClipmapMaterialScript" -ClipmapEditMaterials -NullRHI -unattended
```
