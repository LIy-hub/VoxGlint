# VoxGlint 流体配置与验证（F0–F4.3）

## 使用方式

使用这次构建的 Fabric 桥和 UE 渲染端。默认不需要创建配置。没有增强配置的场景加载原版水面、岩浆材质，原版区段不多发目录。如果已注册的流体启用了某族的独立外观，该世界会在图集建立时选择对应的增强材质，同族普通面也使用这份着色器。共用材质的成本由整个场景承担，即使对应模组液体当时不在视野中。需先保留旧 jar 和旧渲染包，开发版测过后再决定是否部署。

资源包按注册 ID 匹配，例如 `example:mana` 使用 `assets/example/voxglint/fluids/mana.json`。

```json
{
  "schema": 1,
  "id": "example:mana",
  "family": "dielectric",
  "tint": "80ffde",
  "motion": 0.65
}
```

玩家可在游戏实例的 `config/voxglint-fluids.json` 覆盖。以下示例给两种自定义流体选择不同路径，把原版岩浆的表面切回采集层，水保持原样。注册 ID 必须换成实际模组提供的名称，示例不会凭空添加流体。

```json
{
  "example:mana": {"schema":1,"id":"example:mana","family":"dielectric","motion":0.6},
  "example:melt": {"schema":1,"id":"example:melt","family":"molten"},
  "minecraft:lava": {"schema":1,"id":"minecraft:lava","enhanced":false},
  "minecraft:flowing_lava": {"schema":1,"id":"minecraft:flowing_lava","enhanced":false}
}
```

- 配置在场景和图集启动时生成只读快照。改动后重新进入世界。资源包按低到高逐字段合并，玩家文件最后覆盖。源与流动状态按各自注册 ID 设置，不猜名称。没有专用的游戏内配置页。调试时加 JVM 参数 `-Dminecraftue.fluidTrace=true`，在客户端日志搜索 `Fluid faces section=`。记录区段坐标、目录字节、编码方式和按 ID 分组的实际输出面数，重复编译会重复记录。
- 没有匹配配置的模组液体沿用 legacy 标签分类。若模组使用水标签但有自己的动画贴图，可试 captured。确实希望复用水或岩浆材质时选择对应的增强族。原生自绘、管道、容器、方块实体绕过区段采集时，配置不生成缺失的几何。同名方块默认状态没有流体时会记录提示，实际是否捕获仍取决于游戏当前状态和渲染器。
- 每条记录必须有 schema=1、与路径或键一致的 id。只接受表列字段。字段校验不通过的资源项保留下层定义。继承在合并后解析，父项不存在、循环或超深时拒绝受影响的记录。玩家文件有错误时整份不应用，见客户端日志 Rejected。不会修改用户文件。未注册项记录日志并跳过。
- 新 UE 带 `-BridgeDisableFluidProfiles` 启动后重连可停用扩展，适用于对照和回滚。旧 UE 不宣布能力位 38 时，新 Fabric 也不加载流体配置。

| 字段 | 实际作用与限制 |
|---|---|
| family=legacy | 维持当前桥的标签分类和雾。原版是隐式默认值 |
| family=captured | 使用采集到的原始层与 UV，不进入专用水面或熔体路径。相机走已有自定义雾通道，不改变游戏内伤害或流体规则 |
| family=dielectric | 选择 WATER 面、现有水面元数据、光学与相机水介质。相冲突的岩浆标签不允许强制套用。非标准液面几何需要实测 |
| family=molten | 选择 Solid 特殊面和岩浆运动编码。原有发光信息与照明仍独立处理。水标签冲突或没有协商混合岩浆时使用采集层并告警 |
| enhanced=false | 此层强制选择 captured。恢复时删除覆盖或显式指定目标 family。只改变逐流体路径，不能据此承诺共享反射或 FFT 已关闭 |
| extends | 引用另一个完整注册 ID。最多八层（含本项），子项覆盖父项。blockProxy 必须单独声明 |
| tint、fog | 六位 RGB 色码。透明增强族从 tint 估算默认透射与散射，显式系数优先。熔体用 tint 控制热色。fog 控制镜头内雾色，默认同 tint |
| absorptionPerMeter | RGB 三元数组，单位 m⁻¹，单通道 0–5.54。透明增强族使用一米透射率的 8 位量化值 |
| scatteringPerMeter | RGB 三元数组，单位 m⁻¹，单通道 0–0.2。开平方后每通道量化为 3 位 |
| roughness | 透明增强族粗糙度下限 0–0.56，步长 0.08 |
| reflection | 0–1，8 档。控制水面镜面分量或熔体天空响应，调低不关闭公共光照任务 |
| emission | 熔体表面增益，可选 0、0.5、1、1.5，其他有效区间值就近量化。不改方块发光等级或独立光源 |
| tier | high 或 low。低档透明液面跳过部分法线和浪尖采样，熔体走简化热色分支。公共 FFT、涟漪和反射任务不会按 ID 停用 |
| motion | 0–1，缩放水面流向强度、湍流或熔体横向速度，不修改服务端 tick |
| blockProxy | 仅限 1.20.1、同名已注册的 MIFluidBlock 空模型，默认 false。补静态外露面，不模拟流动、碰撞或容器 |

### 模组配置

1.20.1 内置 [fluid-defaults.json](../fabric-bridge/src/mc1.20.1/resources/assets/minecraft_ue_bridge/fluid-defaults.json)，在资源包和玩家配置之前加载。只对已注册且新渲染端支持外观扩展的 ID 生效。Blood、蜂蜜和原油使用透明族，熔钢与熔融红石用熔体族，Liquid Null 保留原始图集。MI 的两个代理要求区段模型没有输出顶点，优先保留原生流体和几何。关闭代理后如果模组没有提供模型，该方块会恢复不可见。其他版本不自动套用这些配置。

## 实现与取舍

- 入口为 FluidProfiles、SectionCapture、SceneMeshStream、WaterCapture、WaterGridStream、LavaFlow、WorldBridge 和 EnvironmentState。按实际 FluidState 解析，编译任务只读快照，材质、网格、接触和镜头按同一族选择。镜头复用 medium，透明增强族传入相同的光学系数，非水介质沿用相机雾路径。
- FluidRuns 记录源区间，SectionMeshEncoder 用真实源顶点和裁剪后的目标桶序号绑定，合并同一桶内连续同源记录。Java 的 nativeLayer 来自分类前的原始 MC 层。旧面与 VXG1 数据都保留。超出帧预算时舍弃新增目录并告警，保留已经编码的几何、分桶和体素，不能指望参数仍然生效。
- BridgeMesher 入口和工作线程使用同一份 BridgeFluidTable 解析器。将表项在解码时折入现有顶点颜色、流向和光照坐标，不新增 GPU 查表或按 ID 建材质。代价是调参需要重建区段，解析完成后 GPU 无独立注册 ID。一个区段和它的小目录一起被现有场景序号、编辑批次及租约管理，避免跨队列目录 ACK 和跨代引用。
- 修改了 SLW、镜头光学与熔体材质分支。群系着色继续沿用现有水体实现。局部波分层不改变 SLW 的可见性和透明排序，也不为每个 ID 单独运行频谱、焦散或反射。

## F4.1–F4.3 近场局部波

在支持 P3 的画质档位打开 `mc.Water.P3 1`。默认 `mc.WaterFFT 1`。临时设为 0 可停用全局频谱和派生焦散，保留实体入水、雨滴和瀑布的局部波。只关闭几何位移时，近景法线和远景仍可使用频谱。没有近景水面时，Clipmap 可单独请求导数和斜率矩。休眠时保留已建资源，未实现按能量分配的页面池。

在 UE 启动时传入 `-BridgeDisableFluidTopology` 并重连，可以保留 F3 的材质和配置并退回旧单层传播。新客户端与旧 UE、旧客户端与新 UE 也使用单层路径。新双方以能力位 40 和 World 标志位 3 确认启用，见[消息 37](../protocol/README.md)。停用后不具备跨层、异种流体隔离保证。

- Fabric 读取真实方块柱，按同源流体分组。顶层沿用原始列数据，重叠时附加下层。若出现第三个水面，保留几何，关闭该列的局部波。熔体、只采集原始材质的液体不加入水面求解。
- 两侧同组、开口相对且水面高差不超过 35/64 格时才能传播。当前只连接同一方块高度的开放水面。未加载、边界待更新、存在碰撞形状时保守封边。瀑布向落点施加单向冲击。组内不同群系可以连通。
- 两个波场在纹理中上下排列。一个池子从上层水池下面延伸到露天处时，边可以从下页连向邻列的上页。事件注入也要检查沿途每道边，避免船尾等大范围扰动直接穿墙。高度或组变化后拒绝复用原位置历史。
- 近场按档位覆盖 32、48 或 64 米。出现上下叠层才启用第二页。下层读取独立法线、泡沫和波高。几何位移仍受顶层安全距离限制，浸没光学和焦散没有改成双层求解。

实机脚本为 `ue-renderer/Scripts/run_fluid_ripple_live.py`，用 JDK 17、1.20.1 Fabric、Create、独立存档及开发版 UE。使用 `--output <新目录> --natural` 验证关闭 FFT 后的定点激发和真实物品落水，另开新目录加 `--with-fft` 验证共存。运行时检查温度，逐帧同步读回 GPU 的波高通道，不能据此测量渲染性能。探针由开发版参数 `-BridgeRippleProbe=<目录>` 启用，不会打入 Shipping 可执行逻辑。

## 协议 v30 可选扩展

保留 PBR 的独立位 37，使用能力位 38 表示区段身份，39 允许外观扩展。仅支持 38 时只发 schema 1。没有扩展记录时旧帧逐字段不变。扩展帧在岸线计数最高位置 1，低 31 位仍是原数量。顺序为六桶几何、水面记录、岸线、旧体素数据、局部目录、面映射、16 字节尾标。均为大端。禁止直接将未剥离目录的尾部送入体素校验。

| 区域 | 内容 |
|---|---|
| 目录项 | u8 ID 字节数，ASCII 命名空间 ID，u8 族（legacy、captured、dielectric、molten 依次 0–3），RGB 三字节，u8 运动权重 |
| 稀疏映射，每段 12 字节 | u8 wireBucket，u8 nativeLayer，u16 局部目录索引，u32 firstQuad，u32 count |
| 紧凑映射，每面 2 字节 | 六桶依次排列，所有四边形均占一项。0 表示无绑定，其余值高 13 位是从 1 开始的目录编号，低 3 位为 nativeLayer |
| 尾标 | u16 schema=1 或 2，u16 目录项数，u32 记录数，u32 旧体素长度，u32 扩展总长度（含自身，排除体素） |

尾标记录数最高位与岸线标记独立。该位为 0 时低 31 位表示段数，目录索引从 0 开始。该位为 1 时低 31 位为全部几何面数，必须等于六桶合计面数。仅在目录不超过 8191 项、段数大于 8 且 2 × 面数小于 12 × 段数时写紧凑映射。固定开销 16 B，每个目录项另加 6 B 和 ID 长度。短区段或长 ID 仍可能超过 5%。只对含新增条目的区段执行附加复制。

World 种子标志的位 0 保留原意。已协商 39 时，位 1 和位 2 分别声明本场景使用增强水面与熔体材质，区段的增强项必须与此声明一致。

未启用对应外观时使用原有 M_McWater 和 M_McLava。启用时按族选用 M_McFluidWater 和 M_McFluidLava。判定依据是本场景实际注册且启用的配置，在场景创建时完成。同一族的多个 ID 共用一次材质选择。即使当前视野里没有模组液体，装有相关模组且启用外观的世界仍可能为原版同族表面承担增强着色器的基础开销。

schema 2 的目录项以族字段最高位标记外观，只有标记项在 motion 后追加 u16。位 15 为低档，12–14 为反射。透明族在低 9 位存 RGB 散射，9–11 位存粗糙度，原 RGB 字节改存透射率。熔体低 9 位存 RGB，9–10 位存亮度，11 位置 1。环境帧在已协商的 80 B 格式后追加版本 1、三字节 RGB、u16 参数和 u16 保留零，仅在进入增强液体时使用。普通帧保持原长。

## 复现

对照实验每轮分别输出到 A1、B1 等子目录。用 `python ue-renderer/Scripts/report_fluid_pairs.py D:\QA --skip 960 --count 1440 --pairs 1 2 3 4 5` 核验回放字节、分辨率、帧数和每轮耗时。

在 Windows 仓库根目录，先构建 MinecraftUEViewerEditor Win64 Development。Fabric 用 JDK 25 启动 Gradle，旧版需要 JDK 17 和 21 工具链。

```powershell
Push-Location fabric-bridge
.\gradlew.bat "-Pminecraft_version=all" assemble verifySettings verifyProtocolParity verifyTerrainSharedMemory verifySectionLighting
Pop-Location
.\ue-renderer\Scripts\Run-WaterP3Fixture.ps1 -Output D:\QA\FluidControl -Scenario fluid-control -Width 2560 -Height 1440 -FrameLimit 24 -PerfSeconds 60
.\ue-renderer\Scripts\Run-WaterP3Fixture.ps1 -Output D:\QA\FluidMixed -Scenario fluid-mixed -Width 2560 -Height 1440 -FrameLimit 24 -PerfSeconds 60
.\ue-renderer\Scripts\Run-WaterP3Fixture.ps1 -Output D:\QA\FluidStress -Scenario fluid-stress -Width 2560 -Height 1440 -FrameLimit 24 -PerfSeconds 60
```

使用未占用的输出目录。mixed 和 stress 需要 PATH 上的 javac、java，生成同样的水面和熔体几何，分别以 1 和 100 个水 ID 调用生产的 FluidRuns 编码。独立的 FluidWireFixture.java 与 test_fluid_wire.cpp 测试小样本及损坏输入。若 UE 关闭能力或场景未正确建立，扩展测试应失败。固定的 P3 摄像机用于可比对照，不代替真实存档。


重新生成材质时给 create_mc_materials.py 所在的 UE 进程设置 MCUE_FLUID_SURFACES_ONLY=1，仅重建 M_McFluidWater 与 M_McFluidLava。使用新目录运行扩展回归，BaselineProject 指向本轮改动前保留的完整已编译项目。

```powershell
.\ue-renderer\Scripts\Run-FluidRegression.ps1 -Output D:\QA\Scenes -Suite scenes
.\ue-renderer\Scripts\Run-FluidRegression.ps1 -Output D:\QA\Mixed -Suite mixed
.\ue-renderer\Scripts\Run-FluidRegression.ps1 -Output D:\QA\Pairs -Suite pairs -BaselineProject D:\QA\baseline\ue-renderer\MinecraftUEViewer.uproject
.\ue-renderer\Scripts\Run-FluidRegression.ps1 -Output D:\QA\Shipping -Suite shipping -ShippingExe D:\QA\stage\MinecraftUEViewer\Binaries\Win64\MinecraftUEViewer-Win64-Shipping.exe
```

真实模组回放使用 `ue-renderer/Scripts/run_fluid_mods.py`，要求本机有 Fabric 1.20.1、JDK 17、相同版本的测试存档和依赖。执行前用 `--help` 查看参数，指定新的输出目录。普通组使用 Fabric API、Biomes O’ Plenty、GlitchCore、TerraBlender、Create、Create Big Cannons、Ritchie's Projectile Library。工业组指定 `--industrial`，将 Create 及其附属替换为 Modern Industrialization 和 Cloth Config。可对同一输入分别指定 `--low`、`--disabled` 或旧端的 `--overrides`。玩家覆盖文件不会被写入原配置目录。

真实资源包重载使用普通组，另传 `--reload-from <此前成功运行的普通组目录>/game`。测试从该目录读取 Fabric 的 1.20.1 intermediary 和事件依赖，用 JDK 17 的 javac 将 FluidReloadProbe.java 编译成一个独立测试模组。只在本次新建的游戏副本内加载。在游戏的客户端线程请求重载，每次更改测试资源包里 create:honey 的 enhanced 开关，观察场景号、材质、分桶和测试池颜色。探针不进入正式 jar。

`-Suite pairs` 使用 24 FPS 上限，每轮丢弃 960 帧后取 1,440 帧。输出包含同场景回放校验、逐轮统计、早期水体 GPU 事件和设备最后 60 个采样点。显卡监控覆盖全机，CSV 中的本地显存统计覆盖 UE 进程，两者需区分。`-Suite mixed` 默认使用 40 FPS 上限（可用 -MixedFrameLimit 设为 24 至 40）。在能读取 NVIDIA 温度及降频状态的机器上，采样阶段发现温度达到 82°C、降频或监控数据失效会中止该次测试。固定几何，依次跑原版、1、10、100 个增强水体 ID 加熔体、原版。对每轮性能 CSV 累计帧时取第 40–100 秒，输出 mixed.json。混合增量以首尾原版两次计时的均值为参照。PSO 未命中次数不代表 PSO 总数。

默认组和工业组均使用 1600×900 离屏回放，保存九个视角，并核对方块、实际面数、介质顺序和颜色。单独复查用 `python ue-renderer/Scripts/check_fluid_live.py <输出目录> --surface`，工业组追加 `--industrial`。这些固定机位阈值只适用于该版测试池。诊断开关 `-Dminecraftue.fluidTimings=true` 记录区段编译、线程分配字节和真正提交的网格、光照、玻璃消息字节。分配量不可用时记录 -1。默认不启用。
