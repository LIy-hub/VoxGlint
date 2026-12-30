# F4.6F 水域环境响应与接线记录

分支 `fluid/f46f`，基线 `b0d7da6`。本分支只包含环境模块、近场数据采集和夹具，公共入口、版本协商、材质接线和 UE 构建由集成分支负责。当前主线的 26.4.1 开发启动器在高档及以上自动启用。没有改动 MC 方块规则、碰撞、游泳、船只物理、原版天气、P3 注入或岩浆渲染。

## 接线清单

1. 双端新增能力位 44 `CAP_FLUID_HABITAT`、World 位 32、消息号 63 `CHUNK_WATER_HABITAT` / `ChunkWaterHabitat`。能力发布仅在 `FBridgeFluidHabitat::Requested()` 且支持分层和修订时开启。在 Fabric 里先调 `waterGrid.beginScene(enabled, revisions)`，再按位或上 `waterGrid.enableHabitat(revisions && supportsHabitat)`。在集成 `WaterGridStream.java` 时保留带 revision 回调的 `WaterGridColumn.frame(...)`，输出再交给本分支的 `WaterHabitatCodec.frame`。原 37 的 revision 逻辑不可替换成旧版。把 63 与 37 一起列入地形队列、长度验证和消息清单。
2. `BridgeViewer.h` 包含 `BridgeFluidHabitat.h`，添加成员 `FBridgeFluidHabitat FluidHabitat;`、`bool bSceneFluidHabitat = false;` 和声明 `bool ApplyChunkWaterHabitat(BridgeWire::FReader Reader, int32 Size);`。World 只在已发布能力、分层、修订、环境四项都成立时接收环境位。接收入口分派消息 63 到此方法。普通 37 校验成功后、相同列提前返回之前调用 `FluidHabitat.DropChunk(Chunk);`。新消息内调用 37 后立即写入本次分类。清场或断线调用 `FluidHabitat.Reset();` 并清场景标志，切世界后再握手。
3. 在 GT 每帧处理完所有触水记录后调用一次 `FluidHabitat.Tick(*GetWorld(), Frame, Contacts);`。即便关掉 P3、无接触或刚禁用也应由渲染入口正常经过此处。仅在所有水纹理与参数就位后调用 `FluidHabitat.Bind(*Mat);`，对活跃水 MID 各调用一次。这样漂浮物可以复用水体位移。由公共 `BridgeFluidFrame.h` 提供 MC XYZ、朝向 X/Z 的水平风向量与强度、游戏时钟、实际世界降水强度、阳光系数、当前拓扑及速度查询。相机所在位置的局地下雪或雨量不能代替世界天气。近场区段和列的任一提交或撤销须改变 `Frame.Revision`。事件接收和提供液体一方须匹配本帧修订。无液体来源的实体可以没有 SourceGroup。
4. 在 `create_mc_materials.py` 的脚本路径就位后 `import mc_fluid_habitat`。在 `build_water` 的原 ice 节点后加 `ice, habitat = mc_fluid_habitat.sample(graph, face_mode, ice)`，原 waves 节点后加 `waves = mc_fluid_habitat.fetch(graph, waves, habitat)`。在系数字符串定义后加 `coefficients += mc_fluid_habitat.COEFFICIENTS`，给 scatter 和 absorb 两个 `graph.custom` 各加 `Habitat=habitat`。水材质资产构建阶段在 `T_WaterArrayFallback` 就绪后执行一次 `mc_fluid_habitat.build(MaterialGraph)`。Cook 包含 `/Game/Bridge/M_McFluidHabitat`。检查两个水材质和漂浮物材质编译日志。

## 协议及观测范围

消息 63 是近场分类与原始水列的原子快照，线上大端。载荷按顺序为 u16 水列正文长度、u16 环境版本 1、u16 分类段数、完整消息 37 正文、每段 u16 起点、u16 长度、u32 观测。水列正文沿用 v2 的 token 掩码及修订值，不含原消息头。正文允许 1036–4632 B，分类段数 1–512，单条总载荷上限 8734 B。段序按顶层 0–255、下层 256–511，每层 Z×16+X，非零连续相同值合并。普通 37 不附加任何字段，接收即撤销上一份环境分类。

| 位 | 观测依据 |
|---|---|
| 0–2 | 首个非纯水方块。0 未知，1 沙，2 泥，3 岩，4 砾石，5 珊瑚。深度饱和时不填 |
| 3–6、7–10 | 同高度邻冰与实体岸线，按西、东、北、南。岸线仅作局地倾向，能否通过只认双向开口 |
| 11–13 | 0 无，1 树叶，2 樱花，3 红树根，4 原木，5 睡莲。沿竖向最多 9 格寻找首个非空气方块。邻列树冠只影响无遮挡的当前格 |
| 14–17 | 天空、雪、雨、寒冷水域。雨雪是该高度降水类型，需要实时世界降水才会触发 |
| 18–21 | 自由水面、冰盖、沙岸、有效。其余保留位必须为零 |

`BridgeFluidEnvironment.h` 把当前区段修订、相容组、本层来源和逐帧气候分别交给消费方。水组号只在采集和 `FWaterAdapter` 选择。仅采集原版纯水，模组代理、积水设备、含水障碍、跨层歧义和第三层溢出不补猜。Fabric 复用原脏列队列，采集范围为相机所在区块向外两圈，丢失区块停止跨块查询。未协商时不建分类数组。协商后仅在切换世界或重连时可停止线上采集，运行时全关会立即终止 UE 模拟和资源使用，但保留已协商会话的分类快照以支持重新开启。

## 实现及限制

- 地形证据同时需要水列、区段 token、正向实际顶面、同高与相容组。连通只沿双向开放、同方块层、中心高差至多 35/64 格的边。按相同世界坐标、组、真实层及相同修订迁移历史。换组、修订缺失、切世界时不继承。区段级修订变化可能提早撤掉同段未改动的装饰。
- 水材质使用连通采样替代旧冰权重，按入射光、床面、深度和气候调整吸收散射。未重新乘 MC 水色。风程使用上风向两条基轴的加权近似。现有焦散继续执行深度和阴影测试。现有 `WaterCapture.contacts`、`RetainShoreHistory` 与顶点工厂提供几何不变时 8 秒退水湿润历史，没有叠加第二层湿膜。没有额外的逐波冲滩湿痕或冰下厚度猜测。
- 漂浮物按世界坐标和发射时段取确定性种子。MC 原生落叶触水事件不可用，仅做水上稀疏采样和短暂光学细环，不重复空中粒子或施加波场冲量。冰片、树叶、花瓣、木屑、植被残片和雪团各有尺寸、速度、寿命。近船横向推离受相邻可达性限制；转角需双路径通过。没有可信跌落转交时不跨越跌落口。复用实际三角面高度及原有 WPO，上一帧数据只追踪中心移动，旋转与波面本身的时序误差仍要看 TSR 回放。屏幕覆盖限制采用保守的尺寸与距离估计。
- 泥沙仅在浅沙床或泥床、可达的足够强触水事件下产生。没有鞋底或船底真实几何时按速度、半径和来源估算触底深度。每格标量采用逐边迎风通量、受限扩散及按秒沉降，步长不超过 1/30 秒。视觉浓度限幅，边界不交换。SLW 近底薄层用等效光程近似，没有水下体积分层求解。小雨、闪电和暴雨扰动仍由现有天气与 P3 负责，雪停后短命雪团消散。贴水雾需要近期降水、低角度增强日照、可降雨露天湿面、周边净空和弱风。它使用一个局部雾组件，遇到瀑布事件退让，默认关闭。
- CPU 存储与单个 viewer 绑定。48×48 两层，地形或视窗变化时只重建该窗口。常规 25 个近场分类块每个 2048 B，另有容器开销。GPU 场 48×96 RGBA32F，原始 73728 B。上限 3 个异步待上传快照，超限先撤销旧图再等下一帧。漂浮物总上限随档位为 20、64、96，每 0.2 秒最多补充 4 个，批绘 1 个无碰撞组件。原始字节、输入网格字节均不代表实测显存或 GPU 时间。
- `mc.Water.Habitat=1` 需在握手前设置。`.Optics` 为 0–1，`.Ice`、`.Debris`、`.Sediment`、`.Mist` 可独立关闭；前四项默认为 1，最后一项为 0。性能档不启动新增任务。均衡档仅面片，高档开始使用近场厚冰、泥沙和可选雾。`.Audit=1` 每游戏秒记录当前列与两层、组件、累计字节和计数；2 额外记录逐实例轨迹。正式计时关闭审计。


## 实机夹具与公共接入

在集成工作区的 `ue-renderer/Tests/FluidRippleProbe.java` 中，当 `stage.startsWith("habitat")` 时，将命令清单与客户端复核分别分派给 `fluidqa.FluidHabitatScenes.commands(stage)`、`fluidqa.FluidHabitatScenes.ready(client, stage, tick)`。tick 从发出该批命令开始计数。每次只在隔离的 1.20.1 + Create 存档副本里执行。初始固定场景禁用随机刻，将 MC 第 -64 至 319 格的测试范围清场，建封闭水池。不要在正常游戏存档执行这些命令。

`run_fluid_habitat.py` 复用 `run_fluid_ripple_live.Trial` 的隔离副本、温控、连接、文件发布和截图入口，需要父脚本识别以下参数。

- `args.extra_probe = "FluidHabitatScenes"`，编译主探针和本夹具，两个 class 都打入临时 mod，哈希记录纳入 inputs.json。未启用该选项时主探针必须仍能编译。
- `args.habitat_audit = True`，非 Shipping 传入 `-BridgeHabitatAudit -FORCELOGFLUSH`，在首轮握手前设置 `mc.Water.Habitat 1`。使用 High，`args.flow_map = True` 代表 `mc.WaterFlowMap 2`。保留 `-BridgeWaterP2CaptureDir` 和 `-AbsLog=<out>/ue.log`。审计标志也强制声明环境能力，以免 ExecCmds 晚于握手。日常模式无需这些标志。
- 只有该审计标志允许模块在指定截图目录每 0.4 秒读取 `habitat-mode.txt`。off 释放动态资源，optics 只开水材质项，full 恢复常规组合。每次记录两行 `HabitatState`，按坐标、层号、修订、模式配对。按种类记录的漂浮物只计镜头下方顶层同高度、水平 8 格内实例，总数与资源指标是整个视窗。普通运行无文件轮询。

集成后由统一调度者运行 `python -B ue-renderer/Scripts/run_fluid_habitat.py --output <新目录>`，其余路径参数同 Trial。脚本依赖同目录的原有工具与 Pillow、NumPy。场景顺序有依赖，不能打乱或接续其他存档。

| 场景 | 关键检查 |
|---|---|
| Base、Ice、Under、Ocean | 深冷海对照、贴真冰的自由水有冰缘与碎块、冰下无重复装饰、撤去冰后不再生成 |
| Deep、Sand、Rock、Coral、Mud、Wade | 暖海深浅沙床对照，同水深只换河床，比较吸收量符号。泥床静止无悬沙，玩家实际入水后要求收到扰动且本格悬沙大于零 |
| Canopy、Leaves、Roof、Roots | 樱花与普通落叶来源分离，头顶玻璃阻断发射，红树林核对根系邻接及碎屑 |
| Desert、Honey、Back、Stack | 暖区真实冰、同坐标换蜂蜜再恢复水、上层沙床下层泥床。下层遮蔽不能继承上层气候 |
| Rain、Snow、Clear、Empty | 可降雨与可降雪区域、实际降水、停雪清除、关闭和恢复、移除镜头下的水 |

场景要求两个连续样本，短暂入水只需一对。检查镜头位置、客户端方块、观察来源、材料响应参数、活跃组、上下层隔离和关闭后资源。预计 33 张原始 PNG。Ice、Sand、Leaves 同机位分别拍关闭、关闭复拍、仅光学、完整四张。Clear 另作完整、关闭、恢复往返。每张保留哈希，`*.samples.json` 记录采样，`habitat.json` 随阶段落盘，全部通过才生成 `habitat-complete.json`。截图只允许 1–64 个字母、数字或连字符。对照在下半屏居中固定框统计 8 位 sRGB 的逐像素平均绝对差、P95、差值超过 4 的像素数和总面积，复拍提供自然时间变化参照。该框包含背景且各次捕获有时间差，数据不能归因为纯水效果。需人工核对厚度、穿插、运动、跳变、色彩及 TSR。脚本会中止并保留当时证据，不能用审计时序评估性能。

## 可复现的独立检查

从工作区根的 VS 2022 x64 开发终端运行 `pwsh -NoProfile -File ue-renderer/Scripts/Test-FluidHabitat.ps1`。默认验证原分支 v1 水列的封装兼容性，追加 `-RevisionGridSource <包含修订回调的 WaterGridColumn.java 路径>` 强制检查 v2 水列和实际修订值。UE 接收 63 只允许 v2。脚本用实际 Java 编码器生成跨语言二进制夹具，MSVC C++20 以 /W4 /WX /Od 验证模型，随后检查材质脚本语法和回放解析器。单独运行 `python -B ue-renderer/Scripts/run_fluid_habitat.py --self-test` 不载入游戏。Java 场景类还可单独用 JDK 17 和 1.20.1 intermediary 客户端、Fabric Loader、Brigadier 和 DataFixerUpper 类路径编译。

第一轮发现三类失败，均保留在此。MSVC C5054 将跨匿名枚举的位运算作为错误，改用相同整型的常量。坏包断言曾将第二段起点 320 的低字节改为 1，实际新起点 257 仍合法，改为长度置零，另外单测高字节置零的真重叠。独立 javac 首次缺少 Fabric Loader 和 JetBrains Contract 依赖，三个 26.x 目标因警告转错误中止，补齐后再测。

`WaterHabitatCapture.java` 单类用各版本本地客户端、既有桥类、Fabric Loader 0.19.5 与注解库 26.0.2，`javac -Xlint:all -Werror -proc:none` 在 1.20.1、1.21.1、26.2、26.3、26.4.1 均通过。这仅验证采集用的 MC API，不覆盖完整 Fabric 打包、跨版本联机或其他类的集成。

2026-12-28 在此分支以主工作区当时的 v2 `WaterGridColumn.java` 作只读输入，脚本运行结果如下。v1 初测为 4117 B 的完整普通帧，包装后负载 4134 B。v2 此例有一个区段修订，掩码和修订合计多 16 B。两种格式额外开销均为两段 22 B，512 段交错最坏增加 4102 B。

```text
java-pass grid=4133 runs=2 added=22 worst_added=4102
wire bytes=4150 truncated_rejected=4150 invalid_ranges=5
E01 west=0.6667 east=0.0833 calm=0.2292
E01 ice=0.750 blocked=60 hull=39 endX=1.8894
E02 sand=0.049157 downstream=0.333034 wall=0.000000
E02 sand_optic=-0.2400 mud_optic=0.1700 deep_sand=-0.0000
E03 bend_30hz=3.80471 bend_120hz=3.78466
E03 petal=1134925173 age=5.800 roof_new=0
E04 covered=inactive cold_sources=0
E05 snow_count=11
domain same_xy_group_swap=pass stale_revision=pass no_consumer_gate=pass
E06 reset_cycles=20 cpu_model_bytes=466768 pass
habitat parser, capture labels and 22 stages verified (no game)
```

E01 是近冰权重、迎风风程与船侧推离后挡墙截停。E02 将浅床扰动沿给定速度场输送，墙外和隔层均为零，开墙后才传播，停源后清空，岩石、过深或触底不足不产生扰动。光学值是本格待合成系数，摄像机像素还受日照、边缘混合、曝光及现有光路影响。E03 给定双折角速度，9 秒后两种采样率相差 0.02005 格。E04–06 覆盖冰下、无冰源冷海、降雪、停雪、动态关闭、20 次重置与同坐标换组。双方修订不符、无消费者、无有效组或多余层号被拒绝。这些数字只验证固定输入下的 CPU 模型和编码，不能推出 UE 帧耗时、预算通过或美术验收。

最终再跑默认 v1 脚本，所有 4134 个截断长度和 5 个坏段被拒绝，E01–06 的数值与 v2 相同。两轮退出码都为 0。`FluidHabitatScenes.java` 用本机 1.20.1 的 `client-intermediary.jar`、Fabric Loader 0.19、Brigadier 1.1.8 和 DataFixerUpper 6.0.8 执行 JDK 17 `javac --release 17 -proc:none`，退出码 0。Python 自检同时核对 C++ 日志字段顺序、22 个场景判据、非法样本、错层与错修订，未启动游戏。

## 仍需集成验收

本分支未启动 UE 或游戏，未生成材质资产、执行 UE / HLSL 编译或实机测量。需要集成后检查实际消息调度、旧端回退、完整五版 Fabric 构建、材质与打包、玩家触水是否抵达 Wade、关闭后渲染线程异步资源释放。天气切换、漂浮物是否压住原版细节、连续水面对照、雨后晨雾、船体侧推、跨区段与切世界等还需实际画面。性能必须另开无审计、固定路径、相同开关的配对试次，记录 GT/RT/GPU、整帧中位数与 P95、显存、重建和上传，按施工方案第 6.4 节的实测剩余预算判定。
