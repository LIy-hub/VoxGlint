# Minecraft Voxel Clipmap

## DX12 渲染

在 UE5.8 Win64 的 DX12/SM6 场景中生成 `AVoxelClipmapActor`，在 GameThread 调用 `SetVoxelSource(OfflineSnapshot)`。Actor 默认跟随首位玩家的 Camera Manager，也能通过 `CameraTarget` 跟随指定相机 Actor 的位置。传入空数据源停止流送并卸载瓦片。

```cpp
AVoxelClipmapActor* Clipmap = World->SpawnActor<AVoxelClipmapActor>();
Clipmap->SetVoxelSource(OfflineSnapshot);
```

内置存档默认使用 PackedArena、体素金字塔和增量流送。`r.VoxGlint.Clipmap.` 下的 `Backend`、`PyramidCache`、`IncrementalStreaming` 默认均为 1。各级环独立跟随相机，复用常驻组件和几何缓冲，按页上传压缩四边形。完整布局模式仍在相机与已提交中心沿任一水平轴相差至少 4 个区块时请求新布局。

旧版静态网格后端（`r.VoxGlint.Clipmap.Backend 0`）为每个非空瓦片注册独立场景代理和静态批次，由 UE 负责视锥和 HZB 剔除。Vertex Factory 按 8 字节步长取数，单通道最多有 65,536 个顶点时上传 16 位索引，否则保留 32 位。默认每个实例每帧提交 6 个瓦片，进程内最多 8 个。`mcue.Clipmap.UploadKiBPerFrame` 默认限制每帧 768 KiB 的顶点和索引上传。单个超预算瓦片可以独占一帧。

主世界实时衔接区的固体在距相机 96–320 格之间，从 UE 延迟光照逐渐过渡到远景光照近似。远处用体素 AO、天空光、半球补光、日月方向和方块光估算明暗，树叶另加逆光透射。PackedArena 的粗级地形省去细级材质的微噪点和宽高光。

`mcue.Clipmap.TerrainShadows` 默认值 1 开启地形日照遮挡，0 关闭，2 显示太阳可见度。内置和外源地形都可用近、远两张 512×512 高度图估算山体投影。每列只取最高固体表面，无法精确表示悬挑、洞穴和多层结构。该近似与 LOD0 的动态投影开关独立。

内置远景启用方块图集时，最内环在边缘渐变到各面的线性平均色。外环默认只读对应面的 1×1 mip，使用相同的群系染色和草方块侧面叠层。开启全距离纹理后，各环按像素采样。没有可用切片的方块仍使用材质表颜色。

内置金字塔降采样时按体素尺度、树叶覆盖范围和厚度判断是否保留树冠。首级过滤孤立叶片和细竖条，更粗级别允许密集树冠中的原木参与判断。树叶材质随距离逐步填补透明孔隙，减轻细碎轮廓闪烁。

内置 PackedArena 的粗级树冠（常规布局中的 LOD1–4）可用半格还原部分高度和间隙。干燥且无需保留方块光的树叶体素记录细一级八个子格的占用，包含树叶间的原木。建网时先保留所有已占子格和与水体、树干等非叶体素相接的整面。如果一侧或多侧全空，就按剩余子格的范围收窄树冠。只剩一个子格时，须有相邻树叶与它共面相接才收窄。跨满三个轴的树冠可切去一条由两个空子格组成、至少一侧临空的棱。新露出的相邻叶面使用各自的材质、染色和保留光照。

瓦片最外层保持原网格。内部按 2×2 列分组，每组先选一处，再把剩余名额分给各组的第二列。优先保留外露树顶的高度变化，选择与相机方向无关。每列最多一处，每组最多两处，每页最多 225 处。细化时先合并完整面，再局部分割有切口的矩形。半格大小随 LOD 变化，仍可能补满部分空隙，新增子网格和面会占用上传与显存预算。

保存世界、Voxy 和 Distant Horizons 的水面使用 `M_ClipmapWater`。该 Single Layer Water 图与区块内 `M_McWater` 共用 P2 光学、世界空间 FFT、坡度方差、空气路径反射和水底透射。已知的邻接水体接触面在网格构建时剔除，外源水面按段合批并保留水底层。FFT 像素覆盖范围增大时，法线中无法解析的频段逐渐进入粗糙度。

固体与水体从已提交半径的 86% 处开始抖动淡出。主世界的内置远景和 Voxy 还分别为连通外缘的缺失区块生成距离场，向内渐变 8 个区块，封闭的内部空洞不作为起点。这层额外渐隐只作用于水体及其接触的固体面，随相机水平距离在 192–320 格之间逐渐增强，保留干燥岸线和树冠。粗级接水标记只控制渐隐，不开启细级水底焦散。Distant Horizons 不使用这层渐隐。

内置距离场依据存档列和已确认尚未生成地形的空区块。Voxy 按已提交页面中实际保留下来的水面和固体顶面标记区块，每个区块一个像素，已知空气不算地表。后台合并更新，通常至少间隔 250 毫秒。移窗时先沿用重叠部分，新进入的区域暂用普通半径渐隐。地表数据不足或仍在载入时，边缘可能移动，岸线也可能断开。渐隐不会补出缺失的水面或地形。

自定义材质需启用 Static Mesh 用法。实时覆盖区、树叶和渐隐边缘使用 Masked，完全覆盖的内部固体可用 Opaque，水材质使用 Single Layer Water。UV0 提供归一化 AO 和 SkyLight，UV1 提供粗糙度和水标记。旧版静态网格的 UV2 提供发光和裙边标记，内置 PackedArena 用 UV5.y 和 UV6.x 分别标记粗级和细级接水面。瓦片停用光追、距离场和 Lumen 间接照明贡献。`bCastLod0DynamicShadows` 可为内置 LOD0 固体开启动态投影，默认关闭。

控制台运行 `mcue.Clipmap.Stats` 查看当前世界的活跃瓦片数、总三角形数、几何缓冲显存以及分帧上传峰值。几何显存包括已提交、待切换、待退役的顶点和索引缓冲字节，驱动分配对齐、临时上传堆、材质与公用渲染目标由各自的 RHI 统计记录。

项目主工程已启用插件并将默认材质加入 Cook。常规 CPU 网格接口继续兼容原有调用。

## 真存档与实时桥接

Minecraft 单人游戏打开世界后，Fabric 通过回环桥接发送真实存档目录与维度。主世界默认启用自动加载，UE 围绕玩家相机读取该存档的已探索区块。在没有桥接路径的会话中，可在 UE 命令行传入 `-ClipmapSave="D:/path/to/world"`。参数也可填默认 `.minecraft/saves` 内的存档目录名。显式使用 `-ClipmapAutoSave` 时，会选择目标维度有效区域文件最多的本地存档。可用 `MCUE_MINECRAFT_HOME` 指定其他启动器的实例目录。外部服务器的远景应使用同一世界的存档副本。

近景按 UE 已提交的实时网格标记每列中 16 格高的区段。内置和外源远景的固体深度、固体表面与水面按同一张区段掩码裁剪。坐标直接使用 Minecraft 方块坐标，换算为 UE 的南、西、上轴以及 100 cm 方块。世界或维度代次变更会取消旧工作、卸载瓦片和清空掩码。

在「视频设置 → VoxGlint → 远景地形」调整显示、自动加载、半径、加载负载和画质。游戏内可按 `Ctrl+Shift+F9` 或在聊天输入 `/voxglint far` 打开此页。半径默认 128，范围为 32–512 区块，步进 16，快捷档为 64、128、256、512。实例设置保存到游戏目录的 `minecraftue-clipmap.json`。加载负载的三档解析并发为 1、2、4，每帧上传预算为 2、6、8 个瓦片和 256、768、1536 KiB。

UE 使用 `mcue.Clipmap.Enabled`、`mcue.Clipmap.AutoLoad`、`mcue.Clipmap.Radius`、`mcue.Clipmap.LoadBudget`、`mcue.Clipmap.Quality`、`mcue.Clipmap.CustomDensityPercent`、`mcue.Clipmap.CustomMaxVoxelSize`。稳定 275 毫秒后应用设置并异步写入 UE 生成的配置目录中的 `VoxGlintClipmap.ini`。显式 `-ClipmapRadius` 在当前进程优先，Minecraft 半径设置仍会保存。可用 `-BridgeNoClipmap` 跳过实时桥接的离线加载。

实时布局都受候选瓦片上限与实测缓冲预算约束。旧布局、准备中的几何和待退役缓冲均计入上传前的容量判断。大半径高精度同时降低解析与上传上限。超过内存预算时逐步降低有效细节，仍超限时缩小有效半径。实际采用的配置记录在 `Clipmap memory limit` 日志。

## 网格构建

内置缓存默认按存档和维度放在 `Saved/ClipmapPyramid`。区域金字塔 `.vgpyr` v11 在 L1 保留干燥且没有保留光照的竖向原木子格占位。完整布局 `.vglod` v15 和增量瓦片 `.vgtile` v13 按需重建。第一次访问 v10 区域时，读取器校验旧目录和全部压缩砖块，从 L0 补算可能含原木的 L1 砖块。已知变更的列仍从 Anvil 读取并逐级更新。缓存损坏时从存档重建。写完临时文件并复核源与材质后才原子替换缓存，原存档只读。首次升级会增加一次性读取和写入，正常飞行不需要为了原木额外读取 L0。

v10 保留的 MCA 头只有扇区位置和秒级时间。离线编辑若在同一秒复用原扇区且没有变更通知，旧缓存无法据此识别该列。实时强制更新通知和写入期间检测到的快照变化仍需处理。排查写入故障可看 `PyramidWriteFailures` 和日志 `Pyramid cache I/O failure stage=`，取消任务和源快照变化单独处理。

实时存档流送优先消费已有数据的页面，最多连续处理 24 批，随后继续构建待加载区域。邻接块缓存同时限制在 256 项和 12 MiB 内，避免挤占下一批读取的临时空间。整区构建中发生保存时，读取器比较两份 MCA 快照的分配位置和扇区内容，局部重建受影响的 2×2 区块及其上层。只在源文件仍匹配时发布，连续变化最多追赶两次，之后按已有机制退避重读。

增量模式按 MCA 区域合并保存通知，每次处理一个区域。仍有读页任务时，上次修补完成后经过 250 毫秒或派发 8 批读页，满足任一条件即可安排下一次修补。游戏模式下，如果上次修补耗时达到 250 毫秒，且移动中仍有待交接页，下一次修补最迟在经过 650 毫秒或派发 20 批读页后具备排队资格，取较早者。读页空闲时可以连续处理保存。磁盘阻塞、源文件重试和在途任务仍会影响完成时间。

视距外的保存依赖桥接通知。当前读取器只为已访问的区域记录延迟通知，每个区域用 1024 位去重，只在对应区块重新进入范围时排队复核。未访问的区域不保留通知，同一世界重启调度器后也不继承旧记录。这两种情况下，如果区块在同一秒内原地覆写、MCA 文件头未变，读取器可能继续使用旧磁盘缓存。

区域缓存发布后，读取器比较已采样体素块的目录记录，忽略文件偏移变化。只有内容发生变化的块和采样这些块的页面需要重新检查，包含上下邻居与跨级接缝。移环时沿用采样邻域和裁剪范围未变的页表项，折返时校验内容标识后才复用保留的几何。

内置流送从第一个非空渲染桶开始记录实际提交的瓦片和所属布局。新布局在视野内细化或退回直接父级时，调度器优先补齐一个 512×512 格区域，包括屏外邻页和空层。折返时仍以该区域上次提交的几何为准。空桶清除记录，传送使旧位置的记录失效。

每个常规读取批次最多 64 页。五级各先尝试取一页，满载交接时另给重试、焦点区域和其他交接最多 16、32、8 个名额，其余名额按比例分配给各环。每四批有一批保留派发顺序，首个读取机会在五级和重试之间轮转。空页、完全遮挡页和内容相同的驻留页可在原批次内先核对目录与邻接标识。完整相邻页只解码网格采样需要的两层外壳，裁剪页和扩展水位等情况仍走完整解码。

游戏模式下，已有页面回执的区域可以延后新布局的启动。从首次延后算最多等 2.75 秒，从区域激活算最多等 4.5 秒，取较早者。水平速度低于每秒 10 格超过 0.25 秒、快速移动方向相对起始方向改变至少 90°、视线转过约 26°、水平或垂直半视角的正切值变化超过 5%、传送或外圈裁剪改变，都会取消等待。空页也有回执，遇到慢读仍可能等到上限。持续快飞时，显示中的布局可能落后于最新请求。

Voxy 桥为粗页和近处可见页各保留最多 128 个候选。粗页队列先按水平距离遍历请求范围内的原生 LOD4 根页，再检查 LOD3 子页，即使父页缺失也会检查。粗页与细化请求均可读时交替取页。细化时按相机到页面包围盒的三维距离优先读取视锥内的近处 LOD0 页，连续优先 3 次后给普通遍历一次机会。严格精度模式另行优先调度必需页。基础遍历第一遍发现各层请求范围内的页及独立的投影细化候选，第二遍发现额外 128 格的移动预取页。新请求可中断第二遍。UE 按 32 格的空间范围检查更细页是否完整覆盖，部分列缺失时仍逐列判断，已知空气可以遮住父页。仅改变读取来源或子页索引提示不会重建相同内容。

UE 通过共享内存头偏移 144 反馈当前 Voxy 配置的原始页剩余额度，预算为 192 MiB。每个在途槽预扣 2.125 MiB。预扣后至少剩 4.25 MiB 才允许读取新页，其中一半留给已发布页的更新。更新按完整新页核算，旧副本由 UE 在事务结束时释放。若移除前折返，仍在保留范围内的页会继续处理待刷内容。额度不足时可继续移除过期页和重新配置。若静止时占用持续增长且没有页面释放，更新也可能暂停。旧版 UE 将此字段保留为零，桥接端沿用原有队列规则。详见[外部远景协议](../../../protocol/external-lod-v30.md)。

验收时分开看 `FirstCommitSeconds`、`ReadyFinalPages / FinalPages` 和 `MissingSourceColumns`。页面就绪包含已确认的空页。内置远景的 `CoverageT95Seconds` 按有数据的列加权，仅计入所有目标页面已就绪且显示版本匹配的区域。计时为 0 表示尚未记录该事件。请用同机位截图核对可见地形。

启用 `MinecraftVoxelClipmap` 插件后，在 GameThread 调用 `IMinecraftVoxelClipmapModule::Get().BuildAsync(CenterChunk, Source)`。`CenterChunk` 使用 Minecraft 的区块 X/Z 坐标。轮询返回值的 `IsReady()` 后用 `Consume()` 移走结果。模块在一个低优先级后台工作线程上完成取数、排布、降采样和网格构建。

数据源实现 `IVoxelSource::Visit`。每次调用读取一个水平瓦片范围和 `Y ∈ [-64, 320)`，提供 Minecraft 方块坐标、LinearRGBA、粗糙度、发光、SkyLight、遮光属性和水固标记。真存档数据源在网格工作线程读取 1 格表面缓存。

半径 128 区块、密度 100% 时，常规五级环的目标半径依次为 8、16、32、64、128 区块，实时桥接主世界的基准为 16、32、40、64、128 区块。最内环用单方块采样并覆盖近景衔接范围。各瓦片为 32³ 个体素，`FTileKey` 使用世界对齐网格坐标。各环外缘对齐到下一级瓦片网格，在仍有粗级邻居的方向留出至少一列瓦片。最外环按请求范围裁剪。

内置增量流送用 `r.VoxGlint.Clipmap.RecenterHysteresis` 控制移环阈值，默认半个对齐步长。启动时先按预设加载，游戏视口的投影焦距稳定 250 毫秒后，再按环边缘粗体素的屏幕尺寸尝试细化。原地变焦也会触发重算。由远到近，每个内环的目标半径最多在对齐后增加一个上级瓦片宽度，保持总半径不变。预计新增页数最多为基础布局的 1/8，还受候选瓦片上限和可用内存限制。每个新增页按 32 KiB 预估，上传时复核实际占用。

变级时，组内新页及采样邻域或裁剪范围变化的页面就绪后，才替换原有显示页。直接相邻的父子级切换时，符合条件的固体瓦片用 10 帧调整内部顶面和相连侧面的共享顶点，最大抬升为细级体素高度的 0.75 倍。瓦片边界、合并面的水平长边和半格几何保持固定。若静止的半格面与可动顶面同高或只高半格，其覆盖范围内的整格顶点也保持固定，遇到边中点时固定两端。含水面或细级水底接收面的瓦片、跨级跳变和外源地形不做这项高度过渡。

不同 LOD 的共有面按较细的网格采样。常规 CPU 网格在贪心合并后，按同线的面顶点切分长边。每个瓦片复用两字完全相同的顶点。固体裙边覆盖两侧同高的可见顶边，向下延伸一个所属瓦片体素。水面共边依靠几何配对，真实高差由侧面覆盖，避免半透明裙边重复混合。`SurfaceIndexCount` 标出每个通道的基础面索引范围，后面的索引为裙边。

常规 CPU 网格每个顶点 8 字节，索引为 32 位相对顶点编号。顶点位置按 `Origin + DecodePositionInHalfVoxels(Word0) * GetVoxelSize() / 2` 转换到 Minecraft 方块世界坐标。`Word0` 高位包含三个半格标记和一个裙边标记。`Word1` 的低 24 位为依次从低到高排列的线性 R/G/B 字节，接着是 5 位粗糙度和水、遮光、发光标记位。法线和绕序使用 Minecraft 的 X/Y/Z 坐标系，Y 向上。

## 验证

在 UE 编辑器执行 `Automation RunTests MinecraftVoxelClipmap`，也可在插件名后追加测试组。用 `.Geometry` 检查环对齐、投影预算、页面交接和高度过渡，`.Pyramid` 检查树冠降采样、缓存往返与发布结果，`.Water.FineWaterReceiver` 检查粗细级接水面。`.Lighting.DirectionalTerrain` 的 GPU 部分需要 SM6，NullRHI 下仅执行 CPU 检查。

实机沿环边界往返并原地变焦，对照 `Clipmap projection` 日志中的 `refined`、`pages`、`base` 和连续画面。用同机位对比日照遮挡开关、树冠和存档边缘的水岸。外源可另跑 `.ExternalLod`，实机核对 `CommittedSource`、`PublishedOwnershipSource`、对应的固体或水面批次和画面，仅凭请求的 `Source` 无法确认已接管。

快飞与折返测试位于 `.Geometry` 组。`ColdHandoff`、`HandoffDirection`、`HandoffEvidence` 和 `HandoffFocus` 检查提前起飞、反向换级、跨帧提交和等待上限。`DispatchFairness` 检查满载分配与重试，`DirectoryHandoff` 和 `NeighborShell` 对照目录判断和邻页解码。保存另跑 `.Geometry.SaveReentry`、`.Geometry.SaveFairness`、`.Geometry.StreamDependencies` 和 `.Pyramid.StreamBrickDelta`。

`Clipmap projection` 的 `plan`、`position` 标识请求布局和位置代次。`Clipmap focus` 记录优先调度结束的原因、回执和剩余页数。`Clipmap handoff queued` 只表示已排队。开发版用 `Clipmap handoff coverage` 的序号对照 `StreamSlotApplied` 和 `StreamSlotRenderFrame`，升降级均为零的区域单列。`Clipmap handoff view` 分别记录首帧通过主游戏视图筛选的细化与退级瓦片、四边形。局部交接无法证明整窗就绪，视图提交也无法证明最终像素可见，仍需核对最终就绪状态与连续画面。

树冠专项可在 UE 编辑器执行 `Automation RunTests MinecraftVoxelClipmap.Geometry.Canopy`。`.CanopyEdges` 检查真实打包后的外表面、材质、相邻面光照和密林面数上限。`.CanopyMorph` 检查半格边中点、斜角接触与合并面的内部。`.CanopyClearance` 从体素生成上下相距半格的叶面，检查 LOD1–3 在升高、下降和中途反向时的间隙，并用远处独立方块确认过渡仍可用。实机应沿同一林缘往返，观察冠间空隙、树干连接和变级过程。

用 `.ExternalLod.VoxyLayerDependencies` 和 `.ExternalLod.VoxyWaterEdge` 检查细页增删、接缝和水岸距离场，用 `.ExternalLod.LosslessRollbackBackpressure` 检查容量反馈、回滚与换场。在仓库的 `fabric-bridge` 目录运行 `.\gradlew.bat :mc26.2:verifyExternalLod` 检查选页顺序和共享内存契约。

实机对比应固定 Voxy 数据库、视距、镜头和预热条件。客户端 `voxySelection` 中的 `coverageQueued`、`visibleQueued`、`baseQueued`、`prefetchQueued` 分别表示粗页、近处可见页、基础页及移动预取候选数。`visiblePublished` 是经近处队列发布的累计页数，不能换算为屏幕覆盖率。`updatesQueued` 只计已进入工作队列的脏页，不含监听器尚未转交的通知。其中 `sentUpdatesQueued` 是可用保留额度刷新的已发页数。`rawFlow=DIRTY_ONLY` 暂停新页并允许刷新已发页，`DRAINING` 表示扣除在途预留后额度不足，`RAW_LIMIT` 表示 UE 反馈的剩余额度已不足一张最坏情况下的原生页。此时 UE 可能尚未触发 `memoryPressure`。移动后还应检查移除队列是否排空、普通页和脏页是否恢复更新。

独立 DX12 游戏进程执行 `Automation RunTests MinecraftVoxelClipmap.RenderFlight`。在本工程可以用以下参数进入独立测试场景。

```powershell
& $UnrealEditor $ProjectPath '/Engine/Maps/Entry?game=/Script/Engine.GameModeBase' -game -d3d12 -sm6 -RenderOffscreen `
  '-ini:Engine:[/Script/Engine.Engine]:GameViewportClientClassName=/Script/Engine.GameViewportClient' `
  '-ExecCmds=r.EyeAdaptationQuality 0,Automation RunTests MinecraftVoxelClipmap.RenderFlight' `
  '-TestExit=Automation Test Queue Empty'
```

飞行测试从 128 区块半径的离线地形出发，以每秒 192 方块飞行 18 秒。用例断言流送切换、复用、退役、上传峰值、截图中的地形覆盖和场景移除后的资源回收。默认保存到 `Saved/ClipmapFlight`，用 `-ClipmapEvidence=<目录>` 改写输出位置。若只采性能，传入 `-ClipmapProfileOnly` 跳过截图读回。CSV 的 `Exclusive/RenderThread/InitViews_Scene` 和 `Exclusive/RenderThread/RenderBasePass` 对应渲染线程上的实测作用域。

`Scripts/Run-ClipmapQuality.ps1 -OutputDirectory <新目录>` 在原生 2560×1440、DX12、关闭 Lumen 的独立进程采集白天、黄昏和高空俯瞰。`-OfflineBudget` 停用这套离线材质用不到的 SSAO 和半透明灯光体积。每个固定镜头先预热，再按显示、隐藏、隐藏、显示的顺序记录相同镜头下的 GPU 时间。输出无覆盖层截图、`stat gpu` 截图、单帧 `ProfileGPU` 明细、带帧分组的 GPU CSV 和 Unreal Insights GPU trace。用相同镜头下显示与隐藏的 GPU 时间差估算离线地形开销。截图和覆盖层采集位于统计窗口之外。

离线验收可传 `-RealSave -SaveDirectory <世界目录> -Radius 128`。未指定路径时，脚本选择默认存档目录中区域文件最多的世界，并从有区块记录的密集地带自动选点。默认输出到 `Saved/ClipmapQuality/RealSave`。实时版开发构建传 `-ClipmapIntegratedEvidence=<目录>`，设置每个相机姿态后依次写入 `clipmap-view.txt` 的 `day`、`sunset`、`aerial`，每个镜头完成后写出同名 `.done`。两种采样的 `gpu.csv` 均可用 `Scripts/summarize_clipmap_gpu.py` 汇总 P95 和峰值。

用完成编译的 Editor 目标执行 Python commandlet 重建远景材质。`-ClipmapEditMaterials` 将材质图加载延后至脚本运行时。附加 `-ClipmapWaterAndEdge` 只重建水面和 Masked 外缘。

```powershell
& $UnrealEditorCmd $ProjectPath -run=pythonscript "-script=$ClipmapMaterialScript" -ClipmapEditMaterials -NullRHI -unattended
```
