<img src="branding/voxglint.svg" alt="VoxGlint 标志" width="96" height="96">

# VoxGlint · Minecraft Java 版的 Unreal Engine 实时渲染器

[中文官网](https://liy-hub.github.io/VoxGlint/zh/) · [English](https://liy-hub.github.io/VoxGlint/) · [贡献指南](CONTRIBUTING.md) · [桥接协议](protocol/README.md) · [体素光照与 Lumen](docs/lighting-pipeline.md)

当前源码版本为 **0.33.0**。Fabric 桥默认面向 Minecraft **26.3**，另有 **26.4.1**、**26.2**、**1.21.1** 和 **1.20.1** 的独立构建。由 0.32.0 升级时，请同时更新主 JAR 和 Windows 渲染器。

[0.33.0 更新说明](docs/release/0.33.0/Release-Notes.zh-CN.md) · [安装与升级](docs/release/0.33.0/先读我-安装与使用.txt) · [下载 Windows x64 整合包](https://github.com/LIy-hub/VoxGlint/releases/tag/v0.33.0)

[![VoxGlint 0.33.0 · 林间飞瀑](docs/images/voxglint-0.33.0-falls.webp)](https://liy-hub.github.io/VoxGlint/zh/gallery.html)

公开源码包含项目自制资源。首次开发启动或打包时，脚本会从本机 UE 5.8.4 生成云层与水体 Niagara 资源。Windows 也可运行 `.\Prepare-RendererAssets.ps1 -EngineRoot $ue` 单独准备。UE、Minecraft、Fab 资源和厂商插件均需自行获取。

单窗口模式下，启动加载显示在 Minecraft 原生窗口中。到主菜单以后，UE 绘制出第一张界面帧才接管显示和输入，Minecraft 原生窗口在交接期间保持隐藏。Minecraft 保留游戏逻辑和交互判定，UE 绘制地形、动态对象和第一人称模型，MC 的 HUD、物品栏、暂停菜单和聊天界面透明叠加在其上。

UE 首次连接时采用 Minecraft 窗口的位置和客户区大小。视频设置里的「全屏」控制 UE 无边框全屏，进入控制模式后也可以按 F11 切换。退出全屏会恢复窗口的位置和大小。窗口模式下可移动、最小化、最大化和还原，也可拖动边缘分别调整宽和高。尺寸稳定约 100 毫秒后，MC 离屏目标跟随 UE 客户区的实际像素尺寸。

单窗口交接后，同一块显卡上的 Minecraft OpenGL 或 Vulkan 可以与 UE D3D12 通过三张共享纹理传输 HUD。HUD 跟随 Minecraft 的渲染帧率。UE 在绘制前取最新完成的纹理，槽满时生产端跳过当前采集。交接前及显卡、驱动或后端不支持互操作时，使用系统内存路径。用 `-BridgeCpuHud` 可强制 CPU 路径作对照。`-BridgeTrace` 记录共享路径的 MC 绘制、发布、UE 采用及槽位不足频率。

Minecraft 发送相机、环境、方块纹理图集，以及有效渲染距离内已加载的区段网格和光源。Fabric 在 Minecraft 区段编译时记录材质语义、面朝向、顶点颜色和方块光/天空光。挖放及光照变化更新受影响的 16×16×16 区段。UE 绘制 Minecraft 同步的 3D 方块选中线框、挖掘裂纹和粒子。

两端使用 v30 协议。升级时以 JAR 声明的渲染器版本为准。每个会话只建立一条双向本机 TCP 连接，开发启动用 `127.0.0.1:39182`，Mod 自动启动使用系统分配的回环端口。键盘、窗口、HUD 握手、图集、区段引用与归还、世界事件、天气和动态网格沿用可靠连接。区段网格、完整区段光源与 MC 权威相机使用 Windows 共享内存。区段保留 v26 的几何、水面、岸线和发光数据布局。

玩家附近的挖放和光照变化在两端获得独立调度预算。重复更新按区段合并，远处区段继续流入。第一人称游玩态沿用 UE 本地转头、MC 灵敏度与 GCD 步进，通过 `overrideEpoch` 和 `teleportEpoch` 处理服务端强制视角及传送。本地转向不会等待位姿缓冲。走路时，UE 按游戏刻连续推进眼位，新刻提前到达时先完成上一段，迟到时最多走到已确认的位置。若短时漏掉一到两刻，且前后位移与匀速直行一致，镜头会平滑接上新的位置。暂停时冻结插值，传送时立即切换。第三人称、平滑相机、骑乘和游戏菜单使用 MC 权威相机。

在 MC 视频设置里调整渲染距离、最大帧率、垂直同步和空闲降帧模式，可即时同步到 UE。「无限制」取消 UE 的常规帧率上限。最小化时上限为 10 FPS，选择「离开时降低帧率」后，无操作超过 1 分钟和 10 分钟时上限分别降到 30 和 10 FPS。视距调高后，等待 MC 加载区块，已加载的区块从近到远传给 UE。视距调低时，超出范围的区块逐帧卸载，保留仍在范围内的网格。视距支持原版的 2–32 区块范围，实际范围取 MC 的有效视距。

### Windows 原生 HDR

打开「视频设置 → VoxGlint 渲染设置 → 概览与显示 → 原生 HDR」。使用配套的 JAR 和渲染器，在 Windows 中为游戏所在的显示器开启 HDR，再在游戏里选择「自动」。新旧实例默认都保持 SDR。切换总画质预设会保留 HDR 偏好。

- **关闭**会使用原有的 SDR 色调映射和界面合成。**自动**按窗口覆盖面积最大的屏幕选择输出。**开启**允许在屏幕缺少峰值数据时先用 1000 尼特，再手动校准。两种模式都要求系统和显示器支持 HDR。渲染器不会改动 Windows 显示设置。
- 实际格式会显示在选项旁。Windows D3D12 发行版使用 HDR10（PQ、Rec.2020），编辑器游戏窗口使用 scRGB（FP16）。换屏、系统关闭 HDR 或输出格式协商失败时会回到 SDR。选中「HDR 输出」可查看原因。其他平台、离屏测试和 `-nohdr` 启动不启用这项功能。
- 进入世界后点击「HDR 亮度校准」。左侧检查近黑层次，中间上半是场景参考白、下半是界面白。右侧加号比背景亮 10%，下方是峰值的 80%、90%、100%。先按屏幕实际能力选择峰值，再调两个白色滑块。屏幕可能自行压缩高光，加号只供参考。按 Esc 或等待 12 秒退出，改动保留。
- 更换输出格式时会暂停帧生成。HDR 下不启用 XeSS 帧生成，scRGB 下不启用 DLSS 帧生成。FSR 帧生成在当前窗口的像素格式与首次呈现不同时暂停，返回原格式后可以恢复。普通超分辨率设置独立保留。
- 路径追踪照片保留原有 PNG 和可选场景线性 EXR。指定 PNG 的视口截图会将 HDR 映射到 SDR，不能用这张 PNG 判断屏幕的绝对亮度。

开发验证见 [原生 HDR 测试说明](docs/native-hdr.md)。

### P1 水体调试

开发版控制台中，`mc.Water.P1 0` 使用 P0 材质响应，`mc.Water.P1 1` 使用逐面水体。几何沿用 Minecraft 提交的轮廓。

| `mc.Water.Debug` | 视图 |
| --- | --- |
| 0 | 正常渲染 |
| 1 | 自由顶面绿、贴玻璃紫、开放跌水蓝、普通裸露侧面橙、底面黄 |
| 2 | 水平流向箭头与视觉流强 |
| 3 | 岸距。紫色表示地表网格在当前面无有效匹配 |
| 4 | 水面高度，绿色通道显示地表网格匹配 |
| 5 | 卷气和入水冲击 |
| 6 | 岸湿和薄膜 |
| 7 | 可发生雨纹的位置 |

用 `python ue-renderer/Scripts/validate_water_v26.py <输出目录>` 生成两个独立的世界流样本。用 `Run-SkyLakeBench.ps1 -HighOnly -WaterP1 0` 和 `-WaterP1 1` 在同一项目生成四种天气的对照和整帧计时 CSV。加 `-GpuEvents` 可同时捕获每种天气的 UE GPU 事件，`-OutputDirectory` 为每轮指定一个新目录。

### P2 水下光学

P2 在色调映射和 Minecraft HUD 合成前，按实际水面、眼位和遮挡逐像素计算水程。下表面仍由 Single Layer Water 绘制，水侧合成处理 RGB 消光和入散射。各画质档默认在相机附近计算折射太阳光、体积散射和焦散。气泡柱来自 Fabric 的实际方块状态。

开发版对照开关是 \`mc.Water.P2\`、\`mc.Water.P2.Interface\`、\`mc.Water.P2.Volume\`、\`mc.Water.P2.Caustics\`、\`mc.Water.P2.Distortion\`、\`mc.Water.P2.Film\`、\`mc.Water.P2.Plankton\` 和 \`mc.Water.P2.Bubbles\`。设为 0 关闭相应效果，设为 1 启用。\`mc.Water.UnderwaterInterface 0\` 可单独关闭下表面折射。

| \`mc.Water.P2.Debug\` | 视图 |
| --- | --- |
| 0 | 正常渲染 |
| 1 | 红通道为湿侧，绿通道表示近处几何判定，蓝通道表示 Minecraft 介质回退 |
| 2 | RGB 依次编码入水距离、出水或遮挡距离、水中光程 |
| 3 | RGB 依次显示水前不透明深度、水面深度差和独立透明层覆盖 |
| 4 | RGB 透射率 |
| 5 | 平面斯涅尔临界角。红色为 Fresnel 反射分量，绿色为透射分量 |
| 6 | 体积入散射 |

用 \`ue-renderer/Scripts/Run-WaterP2Fixture.ps1 -Output <新目录> -Fixture flat -FixedExposure -Probe\` 执行合成回放。可用 \`-RenderPercent 62\` 切换内部比例，\`-RayTracing\` 测试硬件光追，\`-PerfRounds 3 -GpuEvents\` 输出计时。

### P3 水面交互与几何波浪

各画质档默认用 512² 网格模拟相机周围 48 × 48 米的浅水波纹。玩家、活动实体、船体、瀑布和露天暴雨共享同一个模拟。波纹在岸壁反射，在网格边缘 2 米内淡出。船体由动态网格的外形和表面运动识别。

开阔深水的水平静水顶面使用 FFT 和局部波高产生最大 3–8 厘米的垂直起伏。岸距 1.5 格以内的顶点保持原高。传统瀑布落点使用 Niagara 体积雾和飞溅水珠，冰邻接标记控制冷水光学预设和波浪阻尼。

Windows 玩家版与开发启动器使用相同的[自然水体](docs/natural-water.zh-CN.md)规则。渲染器启动时按最终画质档选择。高、纯光栅高、极高和电影级默认启用，均衡与性能默认保留基础水体。可在「水体 → 自然水体」单独开关。切换后关闭并重新开启 VoxGlint，即可按新设置重新连接。

开发版可用 `mc.Water.P3 0` 关闭整组效果，或用 `mc.Water.P3.WPO 0` 单独锁定几何。 `mc.Water.Debug 8` 查看波高，`9` 查看尾迹白沫，`10` 查看几何位移。运行 `ue-renderer/Scripts/Run-WaterP3Fixture.ps1 -Output <新目录>` 回放入水、船尾迹和瀑布，或附加 `-Quality Ultra -Scenario storm` 检查暴雨、屋檐和闪电。

## VoxGlint 设置

在 Minecraft 中打开「选项 → 视频设置 → VoxGlint 渲染设置…」。若同时安装了 Sodium（钠），视频设置页右上角会自动出现「VoxGlint 渲染设置…」入口，点击可无缝进入并在返回时回到 Sodium 界面。

设置界面采用左侧 8 大分类 + 顶栏搜索与实时状态（硬件光追路径、UE FPS、内部渲染分辨率）+ 右侧详情/性能开销面板布局，并在调整曝光、洞穴保底亮度、调色、泛光、云量、大气雾、水体清澈度等视觉滑块时自动切入**透明实时预览**，支持右键单项恢复默认。UE 渲染器按 100 ms 轻量化时间戳检测配置变更，拖动滑块即可实时看到变化。

1. **概览与显示**：总画质预设（性能 / 均衡 / 高 / 极高 / 电影级 / 纯光栅高）、硬件光追开关、内置模板、抗锯齿与超分质量档、动态分辨率与目标帧率、画面锐化，以及与 MC 实时同步的视距、最大帧率、垂直同步、空闲降帧与无边框全屏。
2. **远景地形**可选择数据源、视距、加载预算和精度。单人生成新区块和联机地形记录分别控制，默认都关闭。
3. **光照与阴影**可选择体素 DDA 或软件 Lumen、全局光照与反射档位、半透明前层反射、阴影质量、VSM / 硬件光追阴影、近景接触阴影、日影连续更新、方块动态光源质量与 MegaLights、方块光照与自发光亮度倍率，以及默认开启的**染色玻璃透光（实验性）**。启动时禁用硬件光追仍可使用体素 DDA。
4. **天空与天气**：体积云采样比例、局部低云、云层结构（单层 / 双层 / 三层含卷云）、云层地面阴影、晴天云量、体积雾档位、大气雾浓度、雨后地面打湿与积水反光模式、雨雪粒子密度。
5. **水体**：水体综合预设、自然水体、P1 逐面水体、P2 水下物理光学、P3 水面交互涟漪、FFT 水面几何波浪、瀑布雾气与水花、水面泡沫、水下太阳光柱、水底焦散、水下浮游微粒与气泡柱、正向「水体清澈度」、水下光雾强度、出水镜头水膜与资源包水法线混合。
6. **色彩与后处理**：曝光模式、画面亮度（-2.0 至 +2.0 EV）、明暗平衡（局部曝光）、夜晚与洞穴保底亮度、色彩风格预设（自然 / 暖阳电影 / 清透鲜艳 / 冷冽高对比）与饱和度/对比度/色温、泛光（Bloom）强度、镜头暗角与动态模糊。
7. **材质与表面**：自动贴图凹凸预设与细调（强度、弱色差阈值、最大倾角，退出自动重载资源包）、无缝连接玻璃开关（自动刷新区块网格）、多级纹理与各向异性过滤同步。
8. **摄影与高级**：路径追踪摄影（立即拍摄、打开照片目录、1080p–4K 分辨率、64–1024 采样、可选仅 PNG 或 PNG+EXR、AI 降噪）、实时热生效的右上角 UE 性能浮窗、配置档案导入/导出，以及可折叠的 **专家 / 引擎微调**（保留 TSR 历史缓冲、SMRT 射线数、反射反弹/粗糙度/屏幕追踪、BLAS Region 粒度、地形与动态对象光追范围预算、精确点光源预算和体积雾格宽）。

配置按语义域隔离保存：切换总画质预设会自动重置性能画质与专家覆盖项，但完整保留你的曝光、洞穴亮度、调色、泛光、水体清澈度、云量、自动法线、连接玻璃与拍照等个人偏好。参数仍沿用实例目录的 `minecraftue-quality.txt`、`minecraftue-graphics.txt` 和 `minecraftue-settings.properties`，旧版配置完全兼容。

在「概览与显示」可热切换 DLSS、FSR 和 XeSS 超分，当前设备不支持所选算法时回退到 TSR。所有预设默认关闭帧生成，可选倍数由设备上报。切换帧生成后端需重启渲染器。

资源包重载后会同步新的图集、区段网格和动态模型。地形半透明排序使用网格编译时的视点。背包和快捷栏的图标由 Minecraft 界面绘制。

### 远景地形与存档

[开发与验收说明](docs/architecture-0.31.zh-CN.md) 介绍了权限边界、扩展接口、统计口径和回归步骤。

「远景地形」中的两个开关保存在实例目录的 `minecraftue-clipmap.json`。新实例和未设置这些键的旧实例均默认关闭。关闭后保留已经生成的区块和已有缓存。

- **生成未探索地形**（`generateUnexplored`）允许单人主世界的内置远景预取生成新区块并写入存档，需要同时启用远景和自动加载。开启后存档可能变大。仅自动加载已探索地形无需打开此项。
- **记录联机地形**（`cacheMultiplayer`）允许联机时将服务器已发来的地形保存在本机 `voxglint-farcache`。需要启用远景。正在记录时可用 `/voxglint farcache clear` 清理当前服务器缓存。

正常窗口模式下，只有 VoxGlint 已经接管前台且确认当前世界就绪，这两项功能才会发起新任务。启动中、切到其他应用或返回原版时会暂停，已经交给服务器或磁盘的任务可能完成。

### 切换窗口和排查模组

启动时可按 `Esc` 取消。切换期间如果其他应用在前台，回到 Minecraft 即可继续。游戏内输入 `/voxglint native` 可切回原版或恢复此前的 Iris 光影。出现缺失的机器、材质或灯光时，用 `/voxglint status` 查看窗口阶段和兼容性，用 `/voxglint translators` 查看扩展报告。具体故障和复现方法见 [Translator v1 验收](docs/translator-v1-compat.zh-CN.md)。

## 画质档位

VoxGlint 以原 `2K_HighVisual_40Plus`（RTX 3060 2K 40+ FPS 调优方案）作为「高（High）」基准档位，提供 5 档梯度画质：**性能（Performance）**、**均衡（Balanced）**、**高（High）**、**极高（Ultra）** 和 **电影级（Cinematic）**。旧配置中的 `2K_HighVisual_40Plus`、`Baseline` 和数字 `4` 都映射到「高（High）」。数字 `0`–`3` 依次对应性能至极高，电影级用 `Cinematic`。另有独立的纯光栅高档 `RasterHigh`（数字 `5`），默认 85% 分辨率、调优 VSM 和 SSR，保留高档的天气和水体，不启用体素 GI、Lumen 或 MegaLights。所有预设默认使用 UE 自带 TSR 且关闭动态分辨率与帧生成；窗口尺寸和最大帧率由 Minecraft 视频设置控制。

**Mac 版**手动选择「性能」时，默认使用电影级光栅画质。渲染比例为 100%，TSR 历史为 150%，保留电影级阴影、三层体积云、4 px 雾网格、完整水体和天气效果。光照使用 Minecraft 顶点补光、SSR 和最多 128 盏局部灯，默认关闭硬件光追、软件 Lumen、体素 GI 和 MegaLights。下表的性能列适用于其他平台和 Mac 的 Auto 低显存回退。

| 项目 | 性能 (`Performance`) | 均衡 (`Balanced`) | 高 (`High` · 基准) | 极高 (`Ultra`) | 电影级 (`Cinematic`) |
| --- | --- | --- | --- | --- | --- |
| 分辨率与 TSR 历史 | 58% / 100% | 62% / 100% | **67% / 100%** | 85% / 100% | 100% 原生 / 150% |
| UE 可扩展性组 (`sg.*`) | 1 (低) | 2 (中) | **3 (高，抗锯齿 2)** | 3 (高) | 4 (`@Cine`) |
| 光照与 Lumen GI | 光栅化 (MC 顶点补光) | 硬件 Surface Cache (48px / 4×4 / 32) | **硬件 Surface Cache + 洞穴 Hit (32px / 8×8 / 56)** | 硬件 Surface Cache + 洞穴 Hit (16px 全分积分 / 150) | 全场景 Hit Lighting + 镂空树叶 (8px / 16×16 / 350) |
| 反射 | SSR 半分辨率 | Lumen 软件屏幕追踪 (半分 / 20%) | **硬件光追 Surface Cache (半分 / 1 反弹 / 30%) + 玻璃前层与无效命中补光 + 半分棋盘水反射** | 硬件光追 (全分 / 2 反弹 / 45%) + 玻璃前层 | 硬件光追 (全分 / 4 反弹 / 75%) + 天光 512 |
| 阴影 | CSM 1024×3 (64 格) | CSM 1024×3 (80 格) + 接触阴影 | **CSM 1536×4 (96 格) + 连续日影 + 局部 24 格** | VSM 调优缓存 (SMRT 8 / 局部 48 格 / 15 层) + 0.125° 步进日影 | VSM 原生完整 `@Cine` (8192 页 / SMRT 16 / 无截断 / 连续日影) |
| MegaLights / 局部光源 | 关 (延迟 24 灯) | 2×2 @ 2 spp (512 灯，关前层半透明) | **2×2 @ 2 spp (2048 灯，体积网格 16×64，关前层半透明)** | 2×1 棋盘格 @ 4 spp (2048 灯) | 1×1 全分辨率 @ 4 spp (2048 灯) |
| 生物和粒子照明、远景聚类点光、熔岩喷发附加灯 | 关 | 关 | **关** | 开 | 开 |
| 体积云与体积雾 | 穹顶云 / 关体积雾 | 自适应单层 / 雾 16px×64 | **自适应三层 / 雾 8px×96** | 自适应三层 / 雾 8px×128 | 全分辨率三层 (512/32) / 雾 4px×128 |
| 水体 (P1 / P2 / P3 / 波浪) | 仅 P1 | P1 + P2 (光学/焦散/光柱) | **P1 + P2 + P3 (512² 48m) + FFT 波浪** | P1 + P2 (16 步) + P3 (512²) + 波浪 | P1 + P2 (24 步) + P3 (1024² 64m) + 波浪 |
| 光追几何范围与动态预算 | 无 | 地形 8 区块 / 动态 16 格 32 部件 | **全部地形 / 动态 32 格 96 部件** | 全部地形 / 动态 36 格 160 部件 | 全部地形 / 动态 48 格 256 部件 |

上表描述硬件光追可用时的配置。均衡及以上请求硬件光追但设备不支持时，优先使用软件路径。**软件光追默认使用软件 Lumen。** 如需体素光照，在「概览与显示 → 渲染模式」选「软件光追」，再把「光照与阴影 → 软件光追方式」切到「体素 DDA」。恢复默认设置后，软件光追改回 Lumen。体素 DDA 需要全局光照和新版桥接数据。缺少数据时按可用性回退至软件 Lumen 或光栅。升级后会保留此前手动指定的体素 DDA。显式选光栅和性能档默认使用 SSR 与 Minecraft 顶点补光。

渲染器将实际生效参数写入实例的 `minecraftue-quality.txt.effective`。检查 `VoxelGi`、`VoxelReflections`、`LumenGi` 和 `TravelLighting` 可确认生效路径。直接启动 UE 可用 `-BridgeQualityFile="绝对路径"` 指定实例的画质文件。详见[光照管线、档位与 Mac 实测](docs/lighting-pipeline.md)。

性能/均衡/高档默认使用 CSM（性能 1024×3 / 64 格，均衡 1024×3 / 80 格，高 1536×4 / 96 格），在 CSM 覆盖距离内同样支持水面日月高光与透射焦散遮挡；极高与电影级默认使用 VSM。可在「光照与阴影」中实时切换 CSM / VSM，也可以单独开启「日月硬件光追阴影」（开启后水面的日月直射高光可能穿过实体遮挡，Lumen 硬件光追拥有独立设置）。体积云影遵循当前档位和云影开关，性能档默认使用无体积云影的穹顶云。

## 动态纹理

`AtlasPatch` 同步 Minecraft 已绘制的图集动画，例如水流、岩浆、火焰、下界传送门和资源包定义的方块或物品动画。Fabric 合并同一源 mip 层的邻近区域，异步读回后只发送原来的变化区域，保留原版顺序、插值、透明度和 sprite 边缘填充。单次读回最多 4 MiB，GPU 完成读回并解除映射后才复用缓冲区。UE 原位更新地形 Albedo 图集的各级 mip，以及动态模型已引用的图集基础层。动画复用现有网格和材质。原版动画中辅助图随帧变化的 8 张贴图在配套渲染器上同时发送法线与 PBR 区域，外部 LabPBR 仍随资源包重载更新。地图画面等 `DynamicTexture` 内容沿用纹理行同步，同尺寸更新复用 UE 贴图。

开启 `-BridgeTrace` 后，UE 日志中的 `AtlasPatch` 记录当前场景的补丁包数、更新区域数、方块图集 mip 掩码和传输字节数。可在原地观察火焰或传送门，再切换资源包，检查更新后的图集继续播放。

## 粒子

Minecraft 粒子引擎负责生成、更新和剔除粒子。Fabric 以最高 60 Hz 导出它实际提交的精灵和模型网格。原版的方块碎屑、烟雾、火焰、药水、烟花、振动粒子、物品拾取和远古守卫者幻影都走通用采集。使用 Fabric 粒子工厂注册的模组粒子可以沿用自己的位置、大小、转动、逐帧精灵、颜色和透明度。自定义粒子组可沿用 Minecraft 的精灵、模型和 `submitCustomGeometry` 提交接口。粒子图集和单独贴图随当前资源包读取，重载时重新建立引用。

UE 依据提交时的贴图和混合状态绘制，并使用场景深度遮挡。支持透明度遮罩、普通 Alpha、预乘 Alpha、加法混合和关闭深度检测。自定义网格支持三角形、四边形、三角带和三角扇。模组专用 GLSL、多贴图效果、点线图元及绕过 Minecraft 提交接口的 GPU 绘制需要对应的 UE 实现。开启 `-BridgeTrace` 可在 UE 日志中查看 `ParticleBatch`。

## 动态网格

本地玩家的身体和装备、第一人称手臂和主副手物品、方块实体及生物共用 `DynamicMesh` 和 `InstanceBatch`。桥接从 Minecraft 原版模型提交阶段采集已烘焙的顶点、颜色和光照。本地玩家的身体和第一人称手部分别以最高 60 Hz 更新姿态。身体的脚下坐标随相机逐帧同步，第三人称正面和背面沿用原版相机方向。第一人称手部沿用原版的换手、挥动与使用姿势，按 F1 或切到第三人称时隐藏。其他世界对象最多以 30 Hz 采样，范围受 64 格和 MC 视距限制。每批最多接纳 192 个对象，优先处理准星目标、近处玩家和视野内的对象，给快速转身留出部分预算。顶点、实例和纹理仍可能限制实际覆盖。

批次可引用同一份网格定义。掉落物和已跟踪的近处对象有稳定的部件 ID，UE 为每个部件保留最新姿态和最多三个历史变换，按采样时间插值根位置、旋转和缩放。肢体形变继续采用最新原版网格。连续快照的目标显示时间为采样后 45–75 毫秒，包含桥接耗时，按到达情况缓慢调整。缺少有效时钟时使用接收时间。位移超过四格或采样中断至少 200 毫秒时直接采用新姿态。仅变换变化时复用原组件和网格。硬件档优先为本地玩家分配光追部件，再选择约 32 格内的遮罩世界对象，默认总预算为 96 个部件，世界对象保留至 36 格。实体卸载、消失或移出范围时由下一批清除，切维度或断线时清空动态场景。

玩家皮肤使用写入深度的透明度遮罩，皮肤外层的部分透明像素按遮罩阈值处理。第一人称画面显示相机层的手和物品，身体和手持装备的投影与硬件光追倒影由原版世界模型及主副手挂点决定。相机层的手不会再次出现在倒影里。动态网格在软件路径同步方块光和天空光补光，透明混合物体关闭投影。贴图随资源代次刷新，支持方块和物品图集、单独模型贴图及可读取的动态纹理。附魔光效、专用多纹理着色器和精确的透明面排序仍待接入。

地形沿用 Minecraft 当前图集的多级纹理（mip）和贴图边缘填充。默认地形模式在远处使用三线性缩小，近处保留像素边界。可在 Minecraft 的视频设置中调整多级纹理与纹理过滤，退出设置界面后 Minecraft 重载图集，UE 随后同步。沿长路斜看时可用各向异性过滤保留砖缝，UE 支持 2×、4× 或 8×。对照时可保持 MC 的各向异性设置，以 `-BridgeTerrainNoAF` 启动 UE，在同一图集上关闭各向异性。用 `-BridgeTerrainMip0` 可查看仅采样基础层的效果。

渲染桥接世界时，F3 显示 UE 的平均帧率及帧时间、MC 客户端帧率、UE 视距及已接收的区块列数、已加载及待上传的区段数，以及 UE 当前的限帧与垂直同步状态。帧时间图继续采集 MC 客户端数据。正式版每次启动都隐藏 UE 窗口右上角的调试浮窗。游戏中可直接按 F8 显示或隐藏。开发版默认显示浮窗，可用 `-BridgeHideDebugPanel` 启动时隐藏。浮窗与 F3 同时显示时，F3 的右栏会下移。

## 地形材质、天气和光照

UE 以 4 × 4 区块列为一个 Region 组件，按区段更新各个槽位。以 32 视距的 65 × 65 列为例，满覆盖需要 289 个地形组件。UE 后台线程池解码区段并用面的几何和图集 UV 重建 TBN，渲染线程复用 Region 的顶点页与索引缓冲。顶点流共 32 字节，含本地位置、UNORM16 图集 UV、独立的方块光与天空光 UV、打包切线和顶点颜色。8192 像素图集的最大 UV 量化误差约为 1/16 像素。

地形六桶依次是 `Solid`、`Cutout`、`CutoutNoShadow`、`Foliage`、`Water` 和 `Translucent`。栅栏、门和梯子参与遮罩阴影投射，草丛、花、红石和铁轨关闭阴影。树叶使用双面次表面着色，水面用 Single Layer Water 单独绘制，普通半透明继续按 Region 和区段排序。硬件光追按 Region 提交 BLAS，同帧多个区段的变更合并后只重建一次。Region 保留至多 64 MiB 的全局区段对照数据，逐字节核对变动的顶点流。仅光色变化时上传发生变化的流，复用 BLAS 和有效阴影页。位置、拓扑和遮罩覆盖变化各走对应的更新路径。编辑器游戏模式可用 `-BridgeRegionTrace` 检查 `shadowNotify`、`blas` 和 CPU 提交耗时。[UE 水体着色模型](https://dev.epicgames.com/documentation/unreal-engine/single-layer-water-shading-model-in-unreal-engine)

DX12 SM6 默认使用 Lumen 硬件 GI 和反射、CSM 方向阴影、MegaLights、TSR、自动曝光和 Bloom。Lumen 优先使用 Surface Cache，在封闭洞穴的局部光源附近可切换到命中点光照。软件体素路径在相机周围的 128×96×128 格窗口内，按原生方块和子形状追踪间接光与不透明反射。辐照度缓存在世界空间滚动，漫反射和镜面反射分别重投影、拒绝失效历史并做空间过滤。水面继续使用独立的 Single Layer Water 路径。软件 Lumen 可单独选用近场地形代理。

Minecraft 的日照角驱动太阳与月亮。主世界使用实时捕获的天空光、Sky Atmosphere、体积云和高度雾。降水改变云层、雾和阳光，潜入水或岩浆时切换介质雾。水面用切线法线驱动反射，Single Layer Water 按深度散射和吸收，太阳方向联动水底的动态焦散。普通透明表面使用受光材质和折射。

内置天气把淡积云、浓积云、层积云、高积云、雨层云和积雨云放在同一体积中。卷云使用独立的冰晶层。1 层显示主体与雨雷塔，2 层加高积云，3 层再加卷云。主世界的高度雾、云影和降水共用天气时钟。罕见的热带气旋还需要海域和雷雨条件，测试可用 `-VoxCyclone=mature -VoxWeather=storm`。

Windows 内置体积云按场景分辨率追踪（Mode 3）。均衡、高、纯光栅高和极高档默认根据 GPU 帧时间调整采样预算。手动指定「体积云采样比例」会固定预算，点「恢复预设云采样」可恢复自动调整。旧的 cloudRenderMode 已停用。纯光栅下可以调整体积雾网格，局部低云和附近的 P3 瀑布会按需使用。

内置主云默认采用 1∶1 真实尺度，海平面 Y=63，主云底约 Y=1663，卷云中心 Y=9063。启用体积雾时，潮湿区域还会出现可以飞入的局部低云。可在「天空与天气」中单独关闭「局部低云」，切换画质档时保留这一偏好。

开发测试时可用 `-VoxLocalClouds=1 -VoxCloudValley=1` 在 MC (−58, 231, −72) 固定一片低云。已保存手动云档时，`-VoxCloudAdaptive=preview` 临时使用自动预算，不改设置文件。关闭体积云、电影档和外部云后端仍保留原行为。

用 `-VoxCloud=ci -VoxWeather=clear -VoxCloudSeed=42` 看卷云。开发控制台用 `mcue.Weather.Select cloud cb` 观察积雨云，`mcue.Weather.Select cloud auto` 恢复混合，`mcue.Weather.Select weather live` 恢复 MC 天气。详见[区域天气、七种云型与同机位 GPU 对照](docs/regional-weather.md)。

开发版可以输入 `mcue.Clouds.PreviewNative 1` 对照 Epic 的原始单层预设，输入 `mcue.Clouds.PreviewNative 0` 返回默认的多层预设。

#### 可选 UDS 体积云和 UDW 天气

在 Epic Games 启动器中打开虚幻引擎的 Fab 库，将已购买的 Ultra Dynamic Sky V10 添加到 `ue-renderer/MinecraftUEViewer.uproject`。Fab 会将 UDS 与 UDW 导入 `ue-renderer/Content/UltraDynamicSky`。项目用 Git 忽略该目录。 [Fab 发布页](https://www.fab.com/listings/84fda27a-c79f-49c9-8458-82401fb37cfb) · [Epic 导入说明](https://dev.epicgames.com/documentation/en-us/fab/purchasing-and-downloading-assets-in-fab)

本地开发使用 UE 5.8 的 Editor 目标。首次导入或改动装配脚本后执行以下命令，脚本会编译项目并在 `/Game/UltraDynamicSky/VoxGlint/` 下生成派生资源。原始 Fab 文件保持不变。

```powershell
$engine = 'D:\Program Files\Epic Games\UE_5.8'
.\ue-renderer\Scripts\Install-LocalWeather.ps1 -EngineRoot $engine
.\Start-Bridge.ps1 -EngineRoot $engine -LocalFab -BridgeQuality Ultra
```

`-LocalFab` 仅在本次开发运行中强制开启两个后端。搭配显式的 `-BridgeQuality` 时还会锁定本次画质档位。原有偏好文件保持不变，去掉启动开关后恢复由菜单控制。未安装资源时可以使用内置云和天气。默认打包配置通过 `DirectoriesToNeverCook` 排除 Fab 资产。请勿把派生资源复制到公共 Content 目录。

Mac 上手动选择「性能」时，以下天气选项沿用「电影」列。

| 选项 | 性能 | 均衡 | 高 | 极高 | 电影 |
| --- | --- | --- | --- | --- | --- |
| UDS 云层 | 内置 | 单层 | 双层 | 双层 | 双层 |
| 云隙光柱 | 关 | 关 | 关 | 开 | 开 |
| 镜头雨滴与边霜 | 关 | 关 | 轻微 | 轻微 | 电影 |
| 动态积雪、植被随风摆动 | 关 | 开 | 开 | 开 | 开 |

UDS 使用 `[VoxGlint.UDSCloud]` 的材质、MPC 和参数映射。VoxGlint 继续控制天体、曝光和大气，云影取决于画质设置。UDW 由 `[VoxGlint.UDW]` 的 `AdapterClass` 选择。降水和积雪按 Minecraft 的逐列高度与降水类型计算。气候权重仅驱动表现，材质温度为估计值。开发构建可加 `-BridgeTraceUDW` 检查遮蔽、天气过渡和雷电事件。用 `python ue-renderer/Scripts/validate_fab_atmosphere.py <全新的输出目录>` 运行本地湖景回放，`--builtin` 可单独检查内置路径。

检查云层噪点时，在两个待对比的版本上分别运行一次固定机位回放，每次使用新的输出目录。下例从项目根目录运行，`before` 和 `after` 应分别对应改动前后的渲染器。

```powershell
python ue-renderer/Scripts/validate_fab_atmosphere.py ue-renderer/Saved/CloudNoise/before --tier Ultra --cloud-burst
python ue-renderer/Scripts/validate_fab_atmosphere.py ue-renderer/Saved/CloudNoise/after --tier Ultra --cloud-burst
python ue-renderer/Scripts/measure_cloud_noise.py ue-renderer/Saved/CloudNoise/before ue-renderer/Saved/CloudNoise/after
```

脚本在四个云层机位各采集六张截图，比较单像素高频残差、相邻截图的高频变化和 16 像素分块的明暗对比。截图之间会经过多个渲染帧，云层运动与真实细节也会影响指标。检查雷暴能见度时，可以加 `--fog-density 200` 测试最大雾浓度。

### 原版 PBR 与资源包

开发版以 Minecraft 26.3 的方块图集为基准。运行库包含 1,133 张常规贴图、55 张原尺寸贴图和 41 张动画贴图，共 1,229 张。客户端保留原色，桥接器仅在底图指纹匹配时应用辅助通道。图集贴图数和独立方块数不同，动态实体是否使用地形材质还取决于绘制路径。制作要求见[原版 PBR 视觉规范](docs/vanilla-pbr.md)。

近景砖石、木板等 41 张贴图可试用 POM。启动游戏前设置环境变量 `VOXGLINT_POM=1` 或为 Minecraft 添加 JVM 参数 `-Dminecraftue.experimentalTerrainHeight=true`，需要配套 UE 渲染器和已验证的本地图集缓存。默认关闭。详见[运行库和测试说明](docs/pbr-runtime.md)。

在 Minecraft 中启用 LabPBR 资源包后，外部贴图优先。`_n` 提供切线法线和 AO，`_s` 提供粗糙度、导体、孔隙度和逐像素发光。标准导体用原 Albedo 表现反射色。底图指纹匹配时，内置 PBR 补齐缺失的表面通道。替换底图后不套用原版遮罩，未覆盖的材质使用[内置参数表](fabric-bridge/src/main/resources/assets/minecraft_ue_bridge/terrain_materials.json)。缺失的发光通道沿用地形发光规则。详见 [LabPBR 规范](https://shaderlabs.org/wiki/LabPBR_Material_Standard)。

首次加载一套资源时，Fabric 在后台准备完整的 Albedo、Normal 和 PBR 图集与各级 mip，并将结果写入**当前实例游戏目录**下的 `minecraftue-atlas-cache`。下次同一套资源命中已校验的缓存，可以跳过 LabPBR 解码并让 UE 直接读盘。同一 UE 进程切换维度时，还可复用已经上传的 GPU 纹理。修改内置材质库、资源包内容、图集布局或生成设置会产生新指纹。动画继续原位发送当前帧区域的 `AtlasPatch`，缓存只保存基础图集。若文件丢失、损坏、共享目录不可写或 UE 无法采用该缓存，桥接可走可靠连接的分批图集行传输。正常自动启动已指定实例缓存根，手工启动可传 `-BridgeAtlasCacheRoot="绝对路径"`。

外部和内置材质均未提供法线时，默认使用平坦法线。在「贴图凹凸」中开启「自动法线」后，图集准备阶段按颜色贴图的亮度梯度生成法线。提高强度会增强凹凸，提高弱色差阈值会滤掉更多细小色差，最大倾角限制最强的凹凸。强度为 0% 时停用自动生成，已加载的内置和外部法线仍然有效。自动生成会跳过动画、含透明像素的贴图、草顶和树叶。开发启动时也可用如下开关。

```powershell
.\Start-Bridge.ps1 -BridgeGradientNormals
```

萤石和海晶灯的整块材质都有底光。萤石的晶粒更亮，深褐色暗缝微亮。海晶灯的深青色外圈保持低亮度，内圈明暗纹路跟随 Minecraft 当前动画帧。岩浆块的冷岩壳保留场景照明。灯笼的金属提环与火把木柄保留贴图和环境补光，灯芯按逐像素发光遮罩着色。

钻石、绿宝石、青金石、铁、铜、金、煤和红石及各自的深板岩变种，只在矿物颗粒上叠加微弱的原色自发光。下界石英矿、下界金矿、镶金黑石与远古残骸也有各自的纹理选择。红石矿激活时恢复原有的强发光和环境照明。普通矿石的视觉微光保留 Minecraft 自身的亮度、刷怪条件和区段光源数。常规命名的模组矿石纹理也能从围岩推断颗粒，资源包可以通过 LabPBR 显式指定亮度。

Minecraft 26.2 的原版注册表中，109 种方块至少有一个发光状态，合计 1,626 个发光状态。其中 103 种使用烘焙模型。逐状态核对后，这 103 种方块的 1,568 个发光状态都至少有一个可见模型面能匹配到发光像素。岩浆流体使用实际流面和 UV。末影箱与潮涌核心在方块实体材质中按像素选择发光部位，这两者的直接光仍按方块近似。隐形光源保留其空间位置。末地传送门和末地折跃门的星点由视角投影产生。运行 `gradlew.bat "-Pminecraft_version=26.2" --offline verifySectionLighting` 会在 `build/tmp/verifySectionLighting/texture-emission/vanilla-texture-coverage.csv` 列出每种方块的渲染路径与匹配纹理。

模组和资源包可为普通模型提供 LabPBR `_s` 自发光通道，或给发光的模型元素标注 `light_emission`。解析模型时优先使用这些声明。只有方块报告发光且模型缺少具体部位时，才会从可见贴图颜色估算分布。纯颜色贴图无法可靠区分浅色金属和灯芯，作者遮罩可以指定每个像素的亮度。显式全黑遮罩会关闭相应的发光。

Fabric 按模型的真实 UV、线性颜色和覆盖面积生成光源。表面遮罩使用材质分辨率，直接光用每面最多四片、每方块最多 32 片近似。动画光片跟随 Minecraft 上传的颜色帧，UE 在局部灯光更新时对每片采样 8×8 个位置。灯笼、火把、蜡烛、末地烛、海泡菜和紫水晶簇每格合成一个点光源。点燃的蜡烛蛋糕也只合并蜡烛，蛋糕体继续受光、投影，资源包单独指定的蛋糕表面发光按面保留。灯笼使用水平中心与 22/28 cm 的落地或悬挂高度，半径 9 cm。小灯具本体保留贴图发光和原版光照补光。硬件光追为这些面单独建立不投影的几何，避免灯罩遮住内部补光。近处单灯继承整块流明，关闭体积散射，在阴影距离边缘淡出。

手持、实体、粒子和方块的自动补光默认只负责照亮周围，镜面不额外显示补光点或矩形灯片。模组通过 API 显式添加的独立灯保留高光。调试对照可用 `mcue.Lighting.ProxySpecularLegacy 1` 恢复旧高光，设为 0 恢复默认。

硬件反射从世界模型取形。桥接端按实际图集坐标区分常见原版手持物的发光区域和外壳，未知物品或复杂贴图保留原材质。实体发光层和粒子按纹理遮罩近似透明轮廓。粒子从已提交的画面朝向面片中选取，受动态光追预算限制，最多覆盖 13 格内的 96 个面片和 4 个批次。屏幕外未提交的粒子、预算外的物体和仅使用屏幕空间反射时的画外物体可能没有倒影。

UE 在相机 80 格内复用灯组件。高/极高/电影级档位的 MegaLights 默认预算为 2048 个灯组件（4 spp；均衡档为 512 灯 2 spp），软件与光栅路径默认保留 24–128 盏，其中前 8 盏投射阴影。更远的表面照常按材质自发光。`-BridgeTrace` 的 `SceneLighting` 可查看区段光源数、活跃组件数与组件池大小。

### 自动附加光源

生物和粒子照亮附近物体的动态灯、远景聚类点光与熔岩喷发附加灯仅在**极高和电影级**启用。自动档按实际选中的预设决定，光栅高画质也关闭这几类灯。游戏中降档会撤掉已生成的灯，升档后按当前场景重新选灯。

各档保留材质本身的发光效果、粒子和喷发画面。普通方块灯、手持灯、模组通过 API 明确提交的灯和远景体积补光仍按各自的设置与预算处理。彩窗透光单独控制。

### 染色玻璃的透光材质

在「VoxGlint 渲染设置 → 光照与阴影 → 染色玻璃透光（实验性）」中可实时选择下列模式。默认跟随画质档，手动设置跨档保留。配置键 `glassLighting` 与控制台变量 `mcue.Glass.Lighting` 使用相同数值。旧配置里的 0 和 1 继续有效。

| 模式 | 值 | 默认使用的预设 | 可见效果 |
|---|---|---|---|
| 关闭 | 0 | 手动 | 关闭这套直射过滤和相机光程计算。彩窗材质与原有光栅环境光独立保留 |
| 轻量 | 2 | 性能、均衡、高、纯光栅高 | 在玩家附近约 32×32 格的太阳投影范围内保留第一层玻璃的图案，原有阴影决定石墙等实体遮挡 |
| 增强 | 3 | 手动 | 扩展至约 48×48 格，另选至多两个已有阴影的近景光源位置，各投一面平窗 |
| 物理 | 1 | 极高、电影级 | 按实际厚度逐层计算透射，受支持的后端同时处理相机与局部灯光程 |

轻量与增强需要 Windows 安装版 UE 5.8.4 的桌面延迟投影接口。缺少接口时沿用原透光路径，设置页会显示实际模式。两档都按一格参考光程给玻璃板上色，只取从太阳方向看到的第一层。薄边、低角度与多层窗可能和物理模式不同。增强只选择已有阴影且走普通延迟路径的点光与聚光，默认无阴影的手持灯及 MegaLights 灯不参与平窗投影。透过玻璃看物体时，两档都保留窗面材质的透色。

相邻玻璃方块的完整重合面会被剔除，包括异色玻璃。连接玻璃选项只控制同纹理外沿的合并。透明面保留介质反射、像素外框和雨滴。普通玻璃的透明中心也有反光。原版玻璃采用较低的干燥粗糙度，资源包可用 LabPBR 修改。屏幕空间反射有视野范围限制，画面外物体的倒影取决于前层反射和硬件光追设置。使用硬件反射并开启半透明前层时，窗面可能进入视野时会对 Lumen 表面缓存未命中的光线补算材质。转身离开 12 帧后恢复预设，拆掉最后一扇窗时立即恢复。只有窗面触发时，安装版的自动补算限于前层半透明反射。附近的动态发光表面和小灯具也可能触发补算，此时会覆盖不透明表面和水面。用户强制开启时同样覆盖整个视图。补算会增加 GPU 和显存开销，可通过 `highVisualReflectionHitFallback=0` 关闭。

Windows UE 5.8.4 安装版的桌面延迟路径默认启用局部阴影优化。虚拟阴影按投影灯数和像素数控制页预算，常规点光投影在遮挡一致的区域缩短采样。High 或以下达到 24 盏常规投影灯时，暂停局部阴影静态深度副本，仍完整绘制遮挡物，并保留玻璃透射缓存。高密度常规投影在显存不超过 8 GiB 的显卡上可能自动降低最大阴影尺寸，可用 `mcue.Shadows.LocalCubeFace 1024` 保持原尺寸。使用物理模式时，API 灯也会改走延迟光照，即使附近没有玻璃。大量动态灯会增加时间和显存开销，尤其是原先走 MegaLights 的场景。旧配置显式指定的关闭状态仍然有效。需要比较旧投影时，可给查看器加 `-BridgeLocalShadowLegacy`。实现、画质取舍与诊断选项见 [引擎接入说明](ue-renderer/EnginePatches/README.md)。

在 PrismFoundry 中执行 `/function prism:tp_5_glass`，或从 `/function prism:guide` 选择「区5 · 西窗彩光」。该机位会将世界设为晴天并把时间固定在 10500 刻，便于观察斜射穿过西窗的阳光。正午的阳光主要从透明穹顶照入。

VoxGlint 内置原版 16 色染色玻璃和玻璃板的线性 RGB 透过率，每种颜色的两类方块共用 1 格参考厚度。玻璃板按方块状态的实际形状计算穿行长度，连接、拆放和区段变化会更新形状。已加载区段中的滤光体也会影响画面外经过它们的光线。

模组与客户端资源包可在 `assets/<namespace>/voxglint/light_filters.json` 声明或覆盖同命名空间的方块。对象键是方块 ID 的路径部分，例如下面的 `assets/minecraft/voxglint/light_filters.json`。

```json
{
  "green_stained_glass": {
    "transmittance": [0.055, 0.65, 0.11],
    "reference_thickness": 1.0
  },
  "green_stained_glass_pane": {
    "transmittance": [0.10, 0.80, 0.16],
    "reference_thickness": 0.125
  }
}
```

`transmittance` 是参考厚度下透过的线性光能比例，依次填 R、G、B 三个 `[0,1]` 数值。`reference_thickness` 为正数，单位是 Minecraft 方块。这份示例的玻璃板以 2/16 格为参考厚度。重新加载资源（F3+T）后应用配置。资源包按方块 ID 从低到高优先级逐项覆盖，值为 `null` 会撤销低优先级定义。第三方包可用 `assets/<modid>/...` 为已安装模组的玻璃提供参数。光学形状来自注册方块状态的 `VoxelShape`，可随邻接和方块状态变化。

物理模式在直接光照阶段按实际穿过的厚度逐通道计算 `Tref^(d/dref)`，再叠加各灯贡献。延迟渲染中的点光与太阳各沿光线查询一次，矩形面光取 2×2 个采样点求平均。MegaLights 按采样光线计算透射。原光源保留自身的阴影设置。实时主视图沿相机到最近不透明表面的视线计算同样的透过率，望向天空时则追踪到玻璃区域的边界。

## 安装并启动 Windows 版

Minecraft 26.4.1 需要 Fabric Loader 0.20.1 或更新版本，26.3 和 26.2 的最低版本为 0.19.5。以上目标使用 Java 25。1.21.1 使用 Java 21，1.20.1 使用 Java 17，这两版最低均为 Fabric Loader 0.16.14。五个目标使用独立的 Mod JAR 和协议 v30，可共用一份支持 26.4.1 存档的 0.33.0 渲染器。Windows x64 渲染器需要 DX12 和 Shader Model 6。26.4.1 的单人远景要求渲染器支持新版存档调色板，更新后的渲染器也能读取旧存档。一个游戏实例只安装匹配版本的主 JAR。详见[桥接层版本与迁移](docs/bridge-versions.zh-CN.md)。

1. 下载对应的 Windows 整合包并核对 `SHA256SUMS.txt`。解压最外层，从 `Fabric/<游戏版本>/` 选择一个主 JAR 放进实例的 `mods/`，移出旧版 JAR。26.2 的文件名没有 MC 版本后缀。保留内层 `VoxGlint-Renderer-*-Windows-x64.zip` 完整。若发布页分开提供这两个文件，直接下载匹配的一对即可。
2. 若缺少渲染器，请在标题页打开「VoxGlint 渲染器…」，或到「VoxGlint 渲染设置 → 概览与显示 → 管理 Windows 渲染器」，选择「导入离线 ZIP」。当前源码默认构建的 JAR 不含下载地址，安装页只有离线导入入口。
3. 安装器校验版本、协议和清单中每个文件的大小与 SHA-256，安装到 `voxglint-renderers/<渲染器版本>/`。安装完成后重启实例。默认使用同版本渲染器。只有 JAR 明确指定经验证的其他版本及其清单摘要时，才会复用对应的受管安装。

多个实例共用一份渲染器时，解压内层 ZIP，在各自的 JVM 参数中指定包含清单的目录，例如 `-Dminecraftue.renderer.directory="D:\VoxGlint\minecraftue-renderer"`。更新时一起更换 JAR 和共享目录。若要改用游戏内安装器，先移除这个参数。存档、模组和配置保持实例隔离。

手动安装时，将内层 ZIP 解压到目标实例的游戏目录（与 `options.txt` 同级）。保留原始清单和完整目录。旧版手动目录不匹配时，可以直接从标题页导入新版 ZIP，受管安装优先，不会覆盖原手动目录。

```text
游戏目录/
├── mods/voxglint-<版本>.jar
└── minecraftue-renderer/
    ├── voxglint-renderer-manifest.properties
    ├── Engine/
    └── MinecraftUEViewer/
        ├── Binaries/Win64/MinecraftUEViewer-Win64-Shipping.exe
        └── Content/Paks/
```

像平时一样从 Minecraft 启动器启动该实例。开启 VoxGlint 时，Mod 会拉起 Win64 Shipping 渲染器，等 UE 首帧和窗口准备好后交出前台。授权后等待首帧的上限为标题界面 10 秒、进入世界 20 秒，窗口就绪后单独等待前台确认（最多 1.5 秒）。新实例首次启动时，先在原生窗口完成 Minecraft 的辅助功能引导。渲染器启动失败或发生异常断线时，游戏会恢复原生窗口。退出 Minecraft 时，Mod 启动的渲染进程也会退出。启动和连接信息写入 Minecraft 的 `logs/latest.log`。

在「VoxGlint 渲染设置 → 概览与显示」或 Sodium 视频设置中可随时开关 VoxGlint。关闭后，Minecraft 恢复原生窗口，UE 正常退出，并释放共享 HUD。重新开启会启动新的 UE 进程并同步当前世界。

Minecraft 使用 OpenGL 且安装 Iris 时，可在光影包列表顶部选择「VoxGlint」并应用。切回 VoxGlint 会关闭 Iris 光影，并保留上次选用的真实光影包。选中真实光影包并应用时，Minecraft 会等 UE 退出后再加载该包。光影列表入口已适配 1.21.1 上的 Iris 1.8.8 和 26.x 上的 Iris 1.11.4，界面结构变动时可通过 VoxGlint 或 Sodium 设置开关。Minecraft 使用 Vulkan 时可在 VoxGlint 与原版窗口之间切换。

若 Windows 报告缺少 VC++ 运行库，安装微软的 [Visual C++ x64 运行库](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist/) 后重启 Minecraft。

如需给 UE 指定其他安装位置，可加 JVM 参数 `-Dminecraftue.renderer.directory="D:\Path To\minecraftue-renderer"`。用 `-Dminecraftue.renderer.autostart=false` 可停用自动启动。`--enable-native-access=ALL-UNNAMED` 可消除 Java 25 的本地访问警告。

## 构建与开发启动

Windows 的启动和打包脚本优先选择 UE 5.8.4 源码。安装 Git for Windows、MSVC 和 Windows SDK 后，在项目根目录运行 `.\Start-Bridge.ps1` 即可自动校验、应用[引擎补丁](ue-renderer/EnginePatches/README.md)并增量编译。也可传入 `-EngineRoot` 或设置 `UE_ROOT`，指向包含 `Engine` 的目录。已编译过的源码引擎也会检查依赖。校验失败会停止构建并保留本地修改。

只有启动器安装版 UE 5.8 时，脚本会提示缺少原生引擎补丁。符合版本和着色器校验要求的 Windows UE 5.8.4 可以使用项目内的 RGB 玻璃透射与局部阴影优化，其他安装版保留原有玻璃光函数路径。首次启动或修改项目代码后使用 `.\Start-Bridge.ps1 -Build`。体素 DDA 需要 `Renderer/Private/DeferredShadingRenderer.h` 中的 GI 回调。缺少该接口时渲染器不声明 `CAP_VOXEL_LIGHTING`，也不会要求 Minecraft 发送体素。

### macOS

使用 Apple Silicon、UE 5.8.4 源码、带 Metal 编译器的 Xcode 和 JDK 25。从项目根目录启动。可设置 `DEVELOPER_DIR` 选择 Xcode。Mac 脚本默认沿用 26.2 的 `fabric-bridge/run`，选择其他版本会使用各自的 `run-mc<版本>`。先构建对应目标，首次运行需要下载依赖。

```bash
export UE_ROOT="$HOME/Downloads/UnrealEngine-5.8.4-release"
(cd fabric-bridge && ./gradlew -Pminecraft_version=26.2 check build)
./Start-Bridge-Mac.sh
# 其他版本可设置 VG_MINECRAFT_VERSION，例如 VG_MINECRAFT_VERSION=26.3 ./Start-Bridge-Mac.sh
```

要测试体素路径，在设置中选软件光追、体素 DDA 并打开 GI，进入世界后检查实例目录中的 `minecraftue-quality.txt.effective`。只有 `VoxelGi=1` 表示当前正在用体素 GI。实验性 MetalFX 空间放大可用 `VG_METALFX=1` 启动，默认仍为 TSR。Mac 基准使用 26.2 的独立存档副本，参见[复现实测](docs/lighting-pipeline.md#复现)。

### Windows

在项目根目录构建 Win64 Shipping 渲染器。此步骤需要 UE 5.8、MSVC 和 Windows SDK。可用 `-EngineRoot` 指定 UE 安装路径。渲染端默认输出到 `dist/minecraftue-renderer`。已有同名渲染目录时，可用 `-OutputDirectory` 指定新的目录。

| Minecraft | 主 JAR 目录 | 开发存档 |
| --- | --- | --- |
| 26.4.1 | `fabric-bridge/build-mc26.4.1/libs/voxglint-mc26.4.1-*.jar` | `fabric-bridge/run-mc26.4.1/saves` |
| 26.3（默认） | `fabric-bridge/build-mc26.3/libs/voxglint-mc26.3-*.jar` | `fabric-bridge/run-mc26.3/saves` |
| 26.2 | `fabric-bridge/build/libs/voxglint-*.jar` | `fabric-bridge/run/saves` |
| 1.21.1 | `fabric-bridge/build-mc1.21.1/libs/voxglint-mc1.21.1-*.jar` | `fabric-bridge/run-mc1.21.1/saves` |
| 1.20.1 | `fabric-bridge/build-mc1.20.1/libs/voxglint-mc1.20.1-*.jar` | `fabric-bridge/run-mc1.20.1/saves` |

带 `-api` 和 `-translator-fixture` 后缀的 JAR 供开发与测试使用。

`Package-Renderer.ps1` 默认不带厂商插件。加 `-IncludeVendorUpscalers` 打包全部三家，或用 `-IncludeUpscalers DLSS,FSR` 选择部分。使用官方 UE 5.8 Win64 插件包，将以下插件目录复制到 `ue-renderer/Plugins/Upscalers/` 后重新构建。目录以对应的 `.uplugin` 为准。

| 厂商包 | 插件目录 |
| --- | --- |
| [NVIDIA DLSS 4.5](https://developer.nvidia.com/rtx/dlss) | `DLSS`、`StreamlineNGXCommon`、`StreamlineCore`、`StreamlineDLSSG` 和 `StreamlineReflex` |
| [AMD FSR 4.1.2](https://gpuopen.com/learn/ue-fsr/) | `FSR-580` 内的 `FSR` |
| [Intel XeSS 3.2.1](https://github.com/GameTechDev/XeSSUnrealPlugin/releases/tag/v3.2.1) | `XeSS` |

超分插件在 Win64 DX12 SM6 下启用。DLSS 需要兼容的 NVIDIA RTX 显卡和驱动。AMD 插件会按设备选择 FSR 4 或 FSR 3，XeSS 会选择 Intel 或跨厂硬件路径。

帧生成使用带 Alpha 的独立 Minecraft UI 纹理。`Start-Bridge.ps1 -Build` 会为已安装的厂商插件接入独立 UI 纹理接口，打包时仅处理选中的插件。两者使用同一个补丁脚本并直接修改本地的厂商插件源码。XeSS-FG 在 HDR 下关闭，DLSS-G 在 scRGB 下关闭。

```powershell
.\Package-Renderer.ps1
Set-Location -LiteralPath .\fabric-bridge
.\gradlew.bat "-Pminecraft_version=all" build apiJar verifyNativeWeatherWorld
```

需要用编辑器调试时，可在项目根目录执行以下命令。脚本以离线模式启动 Fabric 开发实例，由 Mod 按当前模式启动 UE 编辑器的游戏模式。首次运行前请先构建对应版本，备好 Gradle 依赖缓存。

```powershell
.\Start-Bridge.ps1 -Build -MinecraftVersion 26.3
.\Start-Bridge.ps1 -Build -MinecraftVersion 26.4.1
# 继续使用旧版开发实例
.\Start-Bridge.ps1 -MinecraftVersion 26.2
.\Start-Bridge.ps1 -MinecraftVersion 1.21.1
.\Start-Bridge.ps1 -MinecraftVersion 1.20.1
```

开发版可运行 `ue-renderer/Scripts/Run-V27ShmFixture.ps1 -OutputDirectory <输出目录>` 验证单连接、共享块归还、近处区段优先以及跨世界清理。附加 `-Captures` 可回放 v26 捕获文件。脚本启动独立的后台 UE 进程并在输出目录保存日志。

### 本地发布候选

在 PowerShell 7 中执行 `./tools/release/Get-ReleasePlan.ps1` 可只读检查版本、协议、安装元数据与 Shipping 测试入口，不启动编译。执行 `./tools/release/Test-ReleasePlan.ps1` 可独立检查预检规则。

构建 1.20.1 或 1.21.1 时还需分别安装 JDK 17 或 21。运行发布验收可用 `-MinecraftJava` 指定对应 JDK 的 `java.exe`。完整验收需要干净的 Git 提交、JDK 25（设置 `JAVA_HOME`）、Python 3.11+、Pillow、psutil、已安装的 Minecraft Fabric 实例与测试存档。新建渲染器还需要 UE 5.8 和上表全部插件。使用两个不存在的同盘目录作为工作区和输出目录。以下命令只生成本地候选，存档测试在副本中运行。

```powershell
./tools/release/Invoke-ReleaseBuild.ps1 -EngineRoot $env:UE_ROOT `
    -ReleaseRef HEAD -ExpectedVersion 0.33.0 -MinecraftVersion 26.3 `
    -WorkDirectory ./release-staging/work -OutputDirectory ./release-staging/candidate `
    -MinecraftInstallation $env:MC_ROOT -MinecraftProfile $env:MC_PROFILE -TestSave $env:MC_TEST_SAVE
```

`-ReleaseRef` 默认为当前提交，可改为明确的分支、标签或提交。脚本构建 Mod 和 API JAR、打包 Shipping、检查 Cook 资产与厂商库，再执行离线安装、软硬件画质切换、单窗口进世界和异常断线测试。符号包与日志只供内部使用。公开包排除本地 Fab 资源，画质验收应使用实际交付的 Shipping 包。

只更新 Mod 时，可在 `fabric-bridge/src/main/resources/assets/minecraft_ue_bridge/renderer-release.properties` 追加两个精确值，`rendererVersion` 取原始候选的渲染器版本，`manifestSha256` 取其 `build-metadata.json` 中的 `rendererManifestSha256`。保留版本及协议占位符，提交后给上述命令加 `-ReuseRendererFrom <原始候选目录>`。脚本校验原始证据、渲染器 ZIP、私有符号包及清单摘要，复用二进制并重新验证新组合。仅协议相同不足以复用。要恢复全量构建，移除两个配对字段和复用参数。

## 分别启动两端

在 PowerShell 中运行。首次启动或修改 C++ 后先编译，需要安装 Unreal Engine 5.8、MSVC C++ 工具链和 Windows SDK。以下命令适用于启动器安装版。使用源码引擎时，启动和打包脚本会自动校验补丁并编译。

```powershell
$ue = 'D:\Program Files\Epic Games\UE_5.8'
$project = 'D:\Minecraft-UE-Renderer\ue-renderer\MinecraftUEViewer.uproject'

& 'D:\Minecraft-UE-Renderer\ue-renderer\Scripts\Prepare-FrameGenerationPlugins.ps1'
& "$ue\Engine\Build\BatchFiles\Build.bat" MinecraftUEViewerEditor Win64 Development "-Project=$project" -WaitMutex -NoHotReload -NoHotReloadFromIDE
if ($LASTEXITCODE -ne 0) { throw 'UE 编译失败' }

& "$ue\Engine\Binaries\Win64\UnrealEditor.exe" $project -game -windowed -ResX=920 -ResY=650 -BridgeTrace -NoSplash
```

`-game` 直接打开游戏窗口。连接前窗口是黑色的。首次启动时 UE 可能需要编译着色器。

下面的命令保留 MC 窗口用于对照。改用 `build` 生成正式实例所需的 JAR。

```powershell
Set-Location -LiteralPath 'D:\Minecraft-UE-Renderer\fabric-bridge'
.\gradlew.bat -PexternalRenderer runClient
```

## 在 UE 里操作

UE 获得焦点后，可直接操作菜单。游戏中键入按键、点击画面或滚动会进入控制模式，首个事件也会转发给 Minecraft。游戏中按下或松开按键、鼠标按钮时，UE 会尝试立即发送。通道忙时仍按队列顺序处理。光标在游戏中锁在 UE 窗口里，打开菜单时恢复可见。

| 输入 | 操作 |
| --- | --- |
| 字母、数字、小键盘、功能键、标点和修饰键 | 沿用 Minecraft 原版绑定，支持按住、松开和组合键 |
| `E`、`T`、`/`、`Esc` | 按默认绑定打开物品栏、聊天、命令栏和暂停菜单 |
| 鼠标相对移动 | 按 Minecraft 的灵敏度和反转设置转头 |
| 左键、右键、中键和两个侧键 | 按 Minecraft 的绑定处理按下、长按和松开，默认包括挖掘、使用和选取方块 |
| 滚轮 | 在游戏内切换快捷栏，在菜单中滚动。保留横向滚轮和高精度滚轮的实际增量 |
| 菜单中的鼠标 | 原版悬停、点击、双击和拖动，支持 Shift 等修饰键 |
| Windows 输入法 | 在聊天、搜索框等可编辑界面选词，确认的文字进入 Minecraft |
| 文件拖放 | 在资源包等界面拖入文件，由 Minecraft 执行原版确认流程 |
| 主触点 | 转为 Minecraft 的左键按下、移动和松开 |
| 切出 UE | 释放鼠标并清除按键状态 |

连接期间，处于游戏画面的 Minecraft 单人世界在失焦时继续运行。在 UE 中可以点击主菜单、选择存档、操作物品栏与暂停菜单，也可以用 `Tab`、方向键、`Enter`、`Esc` 操作支持键盘导航的界面，或在聊天和命令栏输字。关掉菜单后恢复游戏鼠标控制。

MC 的准星采用原版图案和显示条件，叠加时使用普通透明混合。单人场景的菜单保留原版半透明遮罩，UE 场景在菜单后方保持清晰。

桥接转发 Windows 交给 UE 窗口的键盘事件，F8 用于开关 UE 调试浮窗。`Alt+Tab` 和 `Alt+Space` 等系统快捷键由 Windows 处理。游戏中可按 `Esc` 打开菜单再拖动窗口边缘。需要原先的手动解锁组合键时，以 `-BridgeReleaseShortcut` 启动即可启用 `Ctrl+Shift+F12`。

在 UE 开发版窗口中按住 `Ctrl` 再按 `Esc` 下方的反引号 / `~` 键，可开关 UE 控制台。控制台打开时，Minecraft 暂停接收桥接输入。关闭后，重新用键盘或鼠标操作即可继续游戏。

游戏画面加载后，在 UE 窗口按 `Ctrl+Home` 可定格当前机位，用硬件路径追踪渲染一张无 HUD 的图片。截图保留当前构图，默认长边 2560 像素，每像素采样 256 次并启用降噪。同一帧的 sRGB PNG 和场景线性 EXR 使用同一个文件名，保存在 UE 的 `Saved/Screenshots/<平台>/PathTracing` 下（发行版为 `Windows`，开发版为 `WindowsEditor`）。渲染完成后即可恢复操作。

开发版也可以在 UE 控制台运行 `mcue.Photo.Capture`，执行同样的双格式路径追踪截图。UE 自带的 `Shot` 可以快速保存当前画面。

## UE 性能采集

开发启动脚本默认在本机 `ue-renderer/Saved/VoxPerf` 采集当前实例。可在启动前将环境变量 `VG_PERF` 设为 `0` 关闭。`python tools/session_perf.py export <会话名>` 生成分享版，去掉场景坐标、设备标识和跨会话历史。分享前请检查导出内容，保留原始记录供本机分析。

```powershell
.\Start-Bridge.ps1 -Build -BridgeQuality Ultra -PerformanceCapture OnReady
```

`OnReady` 在地形、画质和分辨率稳定约 5 秒后自动采集 240 帧。用 `OnRequest` 可以先进入掉帧场景并固定镜头，然后在另一个 PowerShell 窗口运行启动时打印的 `New-Item` 命令。每次请求都会生成独立的 `capture-*` 目录，可以在同一场景调整一项设置后再采一轮。实例里已有的画质设置仍会生效。

- `frames.csv` 记录整帧、Game／Render／RHI 线程、GPU 总时间和 UE 的 GPU 通道计时。
- 用 Unreal Insights 打开 `timing.utrace`，在 Timing Insights 中查看 CPU 线程与 GPU 队列。搜索 `Minecraft` 可定位区块解码、提交、动态网格、点光更新和 HUD 等桥接事件。
- 对照 `settings.txt` 里的实际输出和内部尺寸、机位、硬件 GI／反射、MegaLights 和异步计算设置。`status.txt` 为 `complete` 时可汇总。采集中途请保持窗口尺寸和图形设置稳定。

```powershell
python .\ue-renderer\Scripts\summarize_bridge_performance.py '<capture-* 目录>' --engine-root 'D:\Program Files\Epic Games\UE_5.8'
```

带 `--engine-root` 时，汇总脚本还会用 Unreal Insights 导出 GPU 异步队列与桥接 CPU 事件，可查到 CSV 里缺少的异步通道。可依次传入多组采集目录，比较整帧耗时相对第一组的变化。GPU 通道可能嵌套，图形和异步计算队列也可能并行。判断某个开关能省多少帧时间时，应对比同机位、同分辨率的整帧数据。

## 验证

1. **初始画面** · 确认启动加载只显示 Minecraft 窗口，主菜单出现后由同位置的 UE 窗口接手。确认任务栏和 Alt+Tab 中只剩 UE，在其中打开单人存档，检查原版热栏、准星及陆续补齐的地形。
2. **走动、跳跃** · 捕获控制后按 `W`、`A` 和空格。跨过区块边界后，UE 应补进新的一排区块并移除远端的一排。
3. **转头和比例** · 在 UE 中向左右转，再上下看。调高视距，让区段持续加载，同时转头、走动和挖放，观察镜头、准星及方块反馈。改变窗口比例，检查准星仍居于场景中心、热栏位于画面下缘。
4. **模型和资源包** · 在 UE 中检查半砖、楼梯、玻璃和一个走区段编译路径的模组方块。重载替换其纹理的资源包，检查模型保持原样并显示新纹理。
5. **跨界挖放** · 在 `X=15` 和 `X=16`（同一高度、同一 Z）验证楼梯的放置和挖掘。检查裂纹贴合模型、松手清除、挖穿后地形粒子出现并消失，再用 UE 区段上传日志确认更新范围。
6. **界面检查** · 按 `E` 打开物品栏，在 UE 内移动物品。按 `Esc` 关闭物品栏，再按 `Esc` 打开暂停菜单。点击「返回游戏」，检查光标恢复锁定。按 `T` 后用 UE 窗口输入文字，按 `F1` 检查热栏和准星一同隐藏或恢复。
7. **释放检查** · 在 UE 里按住 `W`，保持按键并用 `Alt+Tab` 切到另一个窗口。角色应在原版运动惯性结束后停下。切回游戏后，首次按下 `Esc` 应直接打开暂停菜单。
8. **日志** · 用 `Start-Bridge.ps1 -BridgeTrace` 启用采样。现有 `Live` 行记录地形积压、UE 帧时间和 UI 上传状态。`CameraTiming` 行约每秒汇总一次，用 `scene` 对齐世界，按下列字段对比相同帧率和视距下的稳态转头与区段加载。

   - `frames` 和 `reused` 分别是有有效相机的 UE 帧数和复用上次姿态的帧数。
   - `lookFrames` 和 `lookReused` 对应最近 100 毫秒内收到有效相对鼠标输入的帧。`coalesced` 统计当帧采用前被更新姿态覆盖的相机包。
   - `poseP95Ms` 和 `poseMaxMs` 记录 UE 采用相邻新姿态的间隔。样本数为 `poseSamples`。
   - `lookP50Ms`、`lookP95Ms` 和 `lookMaxMs` 从 UE 收到一批鼠标位移的首个输入事件起算，到 UE 采用包含对应回执序号的 Minecraft 姿态为止。`lookSamples` 是匹配样本数，合并后的旧输入可能没有单独的回执样本。该计时截止于 UE 应用相机姿态，屏幕实际显示还要经过渲染和呈现。
9. **远景纹理** · 沿长石砖路缓慢横向转头，比较默认模式与各向异性模式下远处砖缝和条带的变化。靠近树叶、草丛和彩色交界处，检查镂空和相邻贴图边缘。`Minecraft terrain filtering` 日志记录请求模式、实际模式、实际各向异性级别和已加载的 mip 层数。

10. **天空、水面和光源** · 同一画面放置栅栏、矮草、树叶、水和彩色玻璃。执行 `/time set noon`、`/time set midnight` 和 `/weather rain` 比较日月、云与影子。潜入水中确认水下雾。放置和拆除火把或灯笼，观察直接照明和 `SceneLighting` 的活跃计数。
11. **材质重载** · 在资源包界面启用 LabPBR 包。确认 `VoxelAtlas`、`NormalAtlas`、`PbrAtlas` 在同一个 `scene` 到齐后开始加载区段。观察岩石凹凸、金属反射和像素发光。在 `fabric-bridge` 下运行 `./gradlew.bat --offline verifyTerrainAtlas` 可复查打包与通道字节。
12. **动态对象** · 空手与剑之间切换，挥动并举起副手盾牌。用 F1 和 F5 检查第一人称网格清除与恢复。观察箱子、告示牌、两组同类掉落物和生物，拾取掉落物或移除实体后检查残留。日志的 `DynamicMeshes` 行给出世界和手部的批次数、实例数、网格定义数与纹理数。`RigidDynamic` 的 `clock=1` 表示使用采样时钟，`bufferMs` 是目标延迟。可在 UE 编辑器控制台运行 `Automation RunTests MinecraftUEViewer.Motion`，在 60、90、120、144 Hz 下对照新旧算法的逐帧位移误差，并检查暂停、传送和漏刻。

13. **1440p 离屏对照** · 编译编辑器目标后运行 `./ue-renderer/Scripts/Run-V23RendererFixture.ps1 -OutputDirectory ./ue-renderer/Saved/V23QualityBench`。固定合成场景检查实际主分辨率、四档热切、区段投影失效通知、点灯复用及刚体变换。`-Mode Baseline`、`-Mode History100`、`-Mode Fixed70History100` 分别重跑相同场景下的 TSR 对照。`-BridgeQualityTrace` 在场景稳定后输出 240 帧的帧时间和 CPU/GPU 平均耗时。

[线协议](protocol/README.md)
