# VoxGlint 0.31 开发与验收说明

日常游玩的优先级是保护存档、维持交互、保证可见对象完整，最后用剩余时间细化远景。录制时可以在固定镜头下等待完整覆盖，日常模式不等待录制预检。两套模式分别验收。

## 玩家能控制哪些写入

| 操作 | 生效条件 | 关闭后的行为 |
| --- | --- | --- |
| 自动加载已探索地形 | 远景开启，当前世界能提供存档或缓存 | 停止自动加载和依赖它的内置预生成 |
| 生成未探索地形 | 启用远景、自动加载并明确打开 `generateUnexplored`，默认只针对单人主世界，受半径、服务器负载和数据源约束 | 撤销后续请求，已接受的原版任务可能完成，保留已生成区块 |
| 记录联机地形 | 启用远景、明确打开 `cacheMultiplayer`，当前联机世界可由 VoxGlint 渲染并正在传输 | 停止采集并丢弃待采集项，允许已排队的独立快照写完，保留已有缓存 |

托管窗口还要求 `presentation.phase=ACTIVE`、连接和世界相同、当前场景已经发布并收到对应就绪回执。准备期间可读取已有缓存，禁止为预热创建记录目录或执行磁盘配额清理。失焦时撤回预生成请求、暂停缓存采集，限量记住变化的坐标。重新获得前台后再从当前世界提取快照。非托管回放没有桌面接管流程，沿用显式授权与传输条件。

两个写入选项均为实例级，键缺失或值不是 JSON 布尔值时均关闭。它们只控制 VoxGlint 自己发出的请求。原版正常加载、其他模组的预生成与数据库写入不受这两个选项控制。设置变更会写入实例目录下的 `minecraftue-clipmap.json`。

用 `/voxglint status` 检查当前会话。单人测试使用同一存档的独立副本，相同出生点、路线和停留时间。默认组的 `integratedPreloader.submitted` 必须为零。允许组要在未探索区域附近等到计数实际增加，再关闭并确认停止增加。`generated` 只统计完成且有可用区块的任务。联机时检查 `remoteCache.recording`、`queueDepth` 和 `writtenChunks`，切回原版后等队列排空再移动，写入数应保持稳定。

## 扩展对象和环境

- 世界动态对象先按相机视野分组，组内优先交互目标和附近玩家。前后都有候选时按 7 比 1 交错尝试。实际接纳还受顶点及实例预算约束。全局回调可额外探测至多 24 个候选，空回调不占已接纳名额。背后的对象仍可能被截断。
- Translator 同时核算组内纹理、顶点、实例和依赖灯。缺失纹理或预算不足时尝试捕获原版动态几何，成功的空 Claim 明确隐藏动态对象。旧端缺少可选发光层或灯时仍可绘制底材。独立灯可通过纯灯 PartHook 提交。灯与模型进入同一发送队列后，分别验证 UE 采用帧和屏幕结果。用 `/voxglint missed 10`、`/voxglint inspect` 和 `/voxglint translators` 检查遗漏和归属。
- [双层模型示例](../skills/voxglint-translator/examples/BarrelIndicatorTranslator.java) 使用 API v1 新增的 `supportsAdditiveLayers()` 和 `createLayeredModel`。基础层和叠加层共用网格、UV 和姿态，消耗两份实例和顶点预算。按当前连接的能力判断，旧渲染器仍可使用基础模型。
- `/voxglint status` 的 `compatibility` 记录 Sodium、Iris、Voxy、DH 的安装版本、可用钩子、协议能力与观测状态。Voxy 和 DH 的提交回执仍需与实际画面及预期覆盖分开核对。机器启停、资源等待与撤销见 [Translator v1 兼容验收](translator-v1-compat.zh-CN.md)。
- 地形重建或清空时让旧的天气纹理绑定失效。材质就绪后按代次和天气后端重新绑定。维度是否降雨来自 Minecraft 的显式能力，旧数据按原规则解析。主世界天空也可在自定义维度单独使用。默认只给 `minecraft:overworld` 开启轨道过渡。要为具有主世界天空的自定义维度开启过渡，可在渲染器的 Engine.ini 加入下面两行。

```ini
[VoxGlint.Space]
+AdditionalDimensions=example:orbital
```

## 连接与画面接管

正常启动到主菜单时，Mojang 画面淡出后显示 VoxGlint 加载页。按 Esc 或选择“以原版模式继续”可取消本次交接。快速进入世界、首次引导和游戏中手动切换保留原有界面。托管启动时，UE 在创建窗口时就将其隐藏并禁止激活，等到获得授权并完成首帧渲染后才允许显示。

在 `/voxglint status` 的 `presentation` 下看 `phase`、`reason`、`blockingReason`、`failureReason` 和最近 64 条 `events`。同一次启动用 `attempt` 对齐，撤回时更换 `transition`。顶层 `sceneReady` 表示 UE 已确认当前世界，`compiledSectionNotified` 单独记录是否替原版触发了区段完成回调。已进存档再接管时，原版可能早已用完这个回调。

| 阶段 | 实际行为 |
| --- | --- |
| `IRIS_FENCE`、`START_PROCESS`、`PREPARE_SCENE` | 等 Iris 释放、启动进程、传输场景。分别限时 5、180、35 秒。保留 Minecraft 窗口，可按 Esc 取消 |
| `WAIT_FOREGROUND` | 等待玩家返回 Minecraft，30 秒后撤回。标题界面允许无世界 |
| `GRANT` | 授权后最多等 10 秒，供 UE 绘制首帧并返回候选窗口。核对回执、视口代次、场景、进程和窗口。标题加载页保持刷新，进入世界时暂停原版画面 |
| `CANDIDATE` | 窗口验证通过后单独计时，最多请求一次前台。1.5 秒内未确认或其他应用接手则撤回 |
| `ACTIVE`、`BACKGROUND` | 两者都属于 `VOXGLINT_ACTIVE`。仅前者允许远端输入和新写入。失焦时释放按键和鼠标，保留会话。两阶段均可接收当前已接管连接的正常关窗请求，撤回期间拒绝 |
| `DETACH`、`REDRAW`、`REPAIR` | 停用输入和写入。最多等 250 毫秒释放回执，再恢复原版。新帧计数必须超过恢复起点，窗口可绘制且旧进程没有遮挡或捕获。非最小化时等待新帧超出 2 秒会尝试修复显示表面，仍保留未恢复状态 |
| `CLEANUP`、`ISOLATED`、`NATIVE` | 原版可先继续运行。超过 12 秒仍未清理完会隔离旧资源。等待进程、传输和 HUD 资源全部退役后才允许下一次切换，并按需恢复 Iris |

撤回入口是 `/voxglint native`。回归时分别记录原版首个新帧和旧进程退出时刻。诊断中的前台类别用于解释最近一次切换，实际验收还需观察窗口是否可操作。

当外部远景因容量受阻，设置页的数据源提示与 `/voxglint status` 的 `externalLod.memoryPressure` 提醒玩家调小半径。这个信号按当前场景和数据源区分，不影响渲染所有权，不能用它估算完整覆盖半径。没有压力也可能缺源数据。验证完整覆盖仍需检查严格录制预检和实际提交回执。

## 如何解释一次性能采集

在活动场景执行 `/voxglint perf 10`，转动视角、放置和挖掘方块，并观察移动实体。实例 `voxglint/perf` 下的 ZIP 包含 `ue-summary.json`，其中 `directory` 指向本次 UE 采集目录。达到 600 帧上限时 UE 会提前结束，比较两端数据要取重叠部分。查看 `summary.json` 中帧时间 P95、P99、至少 100 ms 的帧数、丢失事件和无效时钟数。

`bridge-timing.csv` 按游戏帧、场景、阶段和序号记录事件，`bridge-percentiles.csv` 按阶段给出统计。没有事件时样本数为零，耗时列留空。

| 阶段 | 序号 | 实际测量区间 |
| --- | --- | --- |
| `lookAck` | 输入序号 | UE 发出视角输入到收到对应的权威相机回执 |
| `editSubmit` | 区段 token | Fabric 首次记下编辑到 UE 提交该区段，淘汰的任务不算成功样本 |
| `worldBatchAdopt` | 动态批次 | Fabric 开始采样到 UE 采用新的世界动态批次 |
| `worldBatchAge` | 动态批次 | 最近一次采用的变化批次距当前帧的时间，静止画面也会增长 |
| `bridgeTick`、`nearTerrain`、`environment` | 相机序号 | UE 侧桥接更新总耗时，以及其中的近景提交、环境更新耗时 |

跨进程样本要求协商[能力位 31](../protocol/README.md)，并校验同机 Windows 性能计数器。单次采集每端限 16384 个桥接事件。用 ZIP 中的 `bridge-latency.json` 对齐 UE 目录中的 `bridge-clock.json`、`summary.json` 和 `bridge-timing.csv`。

```powershell
python tools/interaction_latency.py '<Fabric ZIP>' '<UE 采集目录>' --require-foreground --samples
python -B -m unittest discover -s tools -p 'test_*.py'
```

分析器校验会话、请求、时钟频率和重叠时间，拒绝丢样、倒序和歧义配对。用 `--samples` 导出的原始样本合并计算多轮百分位。区分客户端方块变化、区段标脏、UE 提交、渲染线程执行。单次变化涉及多个区段时按最后一项提交计算，未完成和被替换的结果单列。视角按本地采用、MC 消费和相机确认分列。HUD 处理和内容合成独立计时，动态实例仅抽样跟踪。前台标志不能证明存在真人输入。以上时间均不包含屏幕发光，客户端变化也不等于服务器确认。

Fabric 在两次游戏逻辑更新之间每帧最多额外发送一个已完成的紧急区段。有区块替换或待声明的编辑组时，交由下一次逻辑更新统一处理。实验参数 `-Dvoxglint.interactionEarlyEdit=true` 允许提前向工作线程投递一个独立编辑，默认关闭。光照变化可能让提前编译的结果作废。

UE 仅在队列空闲、没有编辑组和待移除项、已独立持有不超过 64 KiB 数据时提前派发紧急区段。如果本帧刚投递的唯一任务此时尚未完成，就在相机和环境更新后、灯光更新前收取结果。主线程不等待解码，每帧只收取一次，保留代次检查、提交预算和整组提交规则。用 `r.VoxGlint.EarlyTerrainDecode 0` 关闭提前派发。

在全新目录分别计时和验画面。前两行只测 UE 收到描述符至提交的时间。最后一行验证跨区段挖放、旧版本淘汰、缺失成员超时和归还顺序。截图请求必须出现在第一个成员暂存之后、第二个成员暂存之前。按协议，确实缺失成员时仍可能在 200 毫秒无进展后先提交已就绪的部分。

```powershell
python ue-renderer/Scripts/validate_terrain_edit_batches.py --output '<对照目录>' --isolated-edits 120 --isolated-only --defer-decode
python ue-renderer/Scripts/validate_terrain_edit_batches.py --output '<实验目录>' --isolated-edits 120 --isolated-only
python ue-renderer/Scripts/validate_terrain_edit_batches.py --output '<截图目录>'
```

普通模式近景提交按本次桥接更新已用时间分配 1–2.5 ms，有待提交的编辑或移除时为其预留尾段。单个不可分割的任务可能超时。严格录制仍给近景 7 ms。水面网格使用脏矩形上传，整片变化时仍可能全量上传，实际收益要在相同路线和分辨率下比较。

## 交付顺序和判断标准

1. 每次改动跑 Fabric 的 `build apiJar`、真实供应商 JAR 合约、UE 的 `SceneLifecycle`、`NearBridge` 和 `PerfCapture` 测试，以及 [版本配对自检](../tools/release/Test-ReleasePlan.ps1)。核对新建实例、缺键老配置和明确授权三条路径。
2. 用隔离存档和本地联机环境验证写入边界。密集场景同时放置正面交互目标、玩家和背后容器，连续转身检查目标可见性。切维度、重载资源、切回原版并重连接管，核对材质、对象与灯光是否残留。
3. 发布前按 [本地发布候选](../README.md#本地发布候选) 生成并安装实际 Shipping 包，检查断线恢复、软硬件模式和资源缺失。独立记录固定机位的严格覆盖率和默认游玩路线的帧时间。记录机器、数据源、内存上限和渲染分辨率，禁止将放宽预算的结果记为默认成绩。
4. 后续优先记录被淘汰的关键对象和逐对象姿态，再决定是否保留上次姿态。只有采样显示各阶段持续争抢帧时间时，才进一步移动耗时工作或调整预算。扩展环境时沿维度能力增加单独配置，扩展材质时复用能力查询和资源验收，不把供应商或具体模组名称写入通用选择逻辑。
