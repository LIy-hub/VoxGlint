# F4.6E 水体撞击与飞溅

本分支只实现原版水的交互外观。基线为 `b0d7da6`。依赖主工作区的 `BridgeFluidFrame.h` 双端事件、`FTopology::bLinked` 和 `FTopology::Get` 的区段令牌校验。单独检出本分支只能运行无引擎测试。公共入口、主水面材质、泡沫历史、P3 施力与最终实机验收在集成分支完成。

## 接线

1. 引擎的 Python 命令行执行 `ue-renderer/Scripts/create_fluid_impact_material.py`，生成 `/Game/Bridge/M_McFluidImpact`，并核实打包清单。首次启用时才加载。缺失时报告警告并保留旧 Niagara。修复资源后关掉总开关再重新打开。
2. 在 `ABridgeViewer::UpdateWaterInteractions` 已收齐玩家、实体、船、雨、已核实的瀑布命中之后，且在 `WaterSim->UpdateRipples` 前，每帧调用下方入口一次。保留原主波，留出玩家优先级。二次回调只尝试追加小波，受 128 个脉冲总限额及剩余空间约束。没有新增事件的帧也必须推进存量粒子。禁用 P3 时继续调用已有的 `TickSurfaceEffects(DeltaSeconds, false, {})`，该处会清理两条路径。

```cpp
if (WaterParticles)
{
    WaterParticles->TickImpacts(FluidFrame, Contacts, [&](const BridgeFluid::FContact& C)
    {
        AddImpulse(C.Position, C.Radius, -C.Strength, 0.f, FVector2f::ZeroVector);
    });
}
```

3. `WaterParticles->UseFluidImpacts() const` 检查总开关、P3 表面粒子和材质可用性。外部若用它决定是否采集事件，还应检查 `FluidFrame.Topology && FluidFrame.Topology->bLinked`。原来的 `SpawnSurfaceSplash` 与 `TickSurfaceEffects(Dt, true, ImpactFX)` 调用可以保留。新路径在第一帧移除旧表面组件，之后在内部互斥。旧协议和未关联拓扑保留旧路径。真实气泡柱和浮游生物沿用原逻辑，`GetColumns() const` 只向 F4.6a–d 暴露已有列。
4. 主水面包含 `/MinecraftUEViewer/Private/McFluidImpactFoam.ush`。只在读 F4.5 历史时调用 `float McFluidImpactFoam(float2 PositionMC, float Coverage, float AgeSeconds, float TimeSeconds, float2 VelocityMC)`。返回过滤后的覆盖量，接到原受光散射、透射与粗糙度入口。水平位置和速度均按 MC X/Z，单位为格和格/秒。大坐标先用双精度或 LWC 对 256 格取模。关闭历史时保留旧 P3 泡沫。该函数不注入新来源。

## 数据约定

- `FFrame` 为游戏线程当前只读快照。世界切换、重载、瞬移或配置世代切换置 `bReset`。暂停时冻结 `Time` 并传 `Dt=0`。提供实际眼位、浸水状态、档位、MC 水平风、`MinY`、可选的体素与局部流速查询。
- `FContact.Position/Group/Layer/Revision` 是接收面。高度与消息 37 一致，允许约 1/64 格误差。流体发射端填 `SourcePosition/SourceGroup/SourceLayer/SourceRevision`，需与接收面来自同一快照。玩家、实体和雨滴无需虚构一个湿区发射端。瀑布与喷泉必须有完整水源。分离策略在 `WaterResponse::Accepts`，水适配入口 `ConvertWaterContact` 再查两端区段和实际层。换成其他相容组时停用，保留岩浆原路。
- 按单次动作给独立 `Id`，持续源设置 `bContinuous` 并复用稳定 ID。传相对水面速度、正的接触半径、有效水深和正的视觉强度。用 `bPlayer` 预留直接交互，`Wake + bHull` 做船侧排水，普通 `Wake` 做涉水。P3 的负向压力不能直接当作正强度。收到 `Secondary` 不再派生水花。水滴回落在同组、同层、同一格、0.4 格范围和 55 ms 内聚合，单次上限 0.23，每帧至多 8 个反馈。
- 水冠与碎滴共用确定性冠缘曲线，主水滴是闭合八面体，GPU 顶点按发射状态和重力位移，CPU 在同一曲线上做受限扫掠。折返气泡、像素碎滴、漂移雾缕、水片共用一个短时组件，按眼距排序。没有逐滴组件、全屏 Pass、逐滴读回和自发光。波动、覆盖和年龄留在原所有者。

## 开关与诊断

| 开关 | 默认 | 用途 |
|---|---:|---|
| `mc.Fluid.Impacts` | 0 | 1 请求外观替换，仍受 `mc.Water.P3.SurfaceParticles` 和 P3 控制 |
| `mc.Fluid.Impacts.Crowns` | 1 | 水片与深水回弹 |
| `mc.Fluid.Impacts.Drops` | 1 | 立体水滴和像素飞沫 |
| `mc.Fluid.Impacts.Bubbles` | 1 | 撞击卷入气泡 |
| `mc.Fluid.Impacts.Mist` | 1 | 0 关闭，1 受光漂雾，2 另试受限局部雾体 |
| `mc.Fluid.Impacts.Returns` | 1 | 仅已有立体水滴的单代回落 |
| `mc.Fluid.Impacts.Trace` | 0 | 正确性回放逐帧记录，性能回放必须关闭 |

诊断记录来源接收、去重、限额、淘汰、裁剪、回落、组件和网格计数。`packetBytes` 是 CPU 侧动态顶点和索引有效载荷，不能解释为实际 GPU 带宽或显存。游戏线程和渲染收集分别查 `MinecraftBridge_FluidImpacts`、`MinecraftBridge_GatherFluidImpacts`。每帧最多接收 256 个有效候选，每场景最多保留 8 + 6 × Tier 个冠带、64 + 80 × Tier 个粒子。缓存上限 512 列，体素光照探测 48 次，档位 2 可选 2 个雾体，更高档至多 4 个。这些是固定保护上限。单资产、单视图批绘也需要实测透明过绘和实际提交。

## 可复现验证

运行 `pwsh -NoProfile -File ue-renderer/Scripts/Test-FluidImpacts.ps1`。2026-12-28 在 Windows、VS 2022 Build Tools 17.14.33、MSVC 14.44、Windows SDK 10.0.26100 下以 C++20、/W4、/WX、/O2 跑生产运动核。输入、断言和固定种子见同目录 `test_fluid_impacts.cpp`。DXC 单测直接包含两份 HLSL，分别以 vs_6_0、ps_6_0 和 -WX 通过。材质生成脚本通过 Python AST 解析。

下表为合成斜入水，不含真实客户端序列。接收面 Y=0.875，深池深度 3 格，浅池 0.29 格，入射速度 (3, −9.9, 0.4) 格/秒，传入两个相同 ID，均仅接受一次。回落数是聚合后输出的回调次数。

| 模拟 Hz | 场景 | 冠高峰值/格 | 立体滴峰值 | 回落数 | 裁剪计数 |
|---:|---|---:|---:|---:|---:|
| 20 | 深池 | 1.1175 | 7 | 7 | 10 |
| 30 | 深池 | 1.1258 | 7 | 7 | 10 |
| 60 | 深池 | 1.1258 | 7 | 7 | 10 |
| 120 | 深池 | 1.1258 | 7 | 7 | 10 |
| 60 | 浅池 | 0.3320 | 7 | 7 | 10 |
| 60 | 近墙 | 0.8000 | 4 | 4 | 27 |

- 已通过持续瀑布重复候选的 20/120 Hz 三秒对照，各 13 次发射、雾缕峰值 6。暂停不增发，入水移除空气雾，卸载无派生反馈。256 个雨滴候选仍能接受玩家。覆盖同坐标换组、交换层、源与接收方修订错位、恢复后同 ID 有效事件和关闭全部响应后零查询、零活跃历史、零输出。
- 首轮浅池冠高 0.4014，超过预设 0.39，已下调浅水高度。30 Hz 一次回落因错误要求交点与步末同格而漏报，现按抛物线交点重查。高强度雾初始半径大于离水高度导致全部被裁，已抬升出生位置。顶板仅留 0.025 格时仍能出现水下派生物，现拒绝净空不足 0.04 格的来源。这四项失败均在原判据下复测通过。
- 已提供引擎测试 `MinecraftUEViewer.SceneLifecycle.Fluid.WaterImpactAdmission`，覆盖两端区段令牌延迟、同高换组及恢复、禁止递归。尚未在 UE 编译或运行，未生成或烘焙新材质。独立 DXC 也未覆盖 UE 材质翻译和速度通道。
- 待实机核对 V01–V07 的三机位、旧 Niagara A/B、P3 主波、TSR 运动矢量、双面排序、玻璃、暗洞、过绘、资源回收和整帧预算。统计有效时段及重建峰值，不以静水稀释跳水。抽样次数、Frame、GPU、P95/P99、显存均无本分支实测结论。
- 当前以确认的静态列高贴合下缘，缺少逐点 P3 波高读回。遮挡使用互通水列与净空近似，体素光照只能辅助判断，无法精确恢复半砖等局部形状。对未知、无水、跨台阶和不匹配层保守终止，不在干地写湿痕。可选镜头附着水滴、局部折射、彩虹和 C 档高精度参考未实现，沿用现有出水膜。

## F4.6E 实机正确性夹具

`ue-renderer/Scripts/run_fluid_impacts.py` 继承 `run_fluid_ripple_live.Trial`，复用隔离存档、GPU 温度监控、进程清理、服务端指令与客户端确认、P3 被动读回。启动脚本只用于正确性检查。强制刷日志、成像捕获和 GPU 同步读回都会干扰耗时。

```powershell
python -B ue-renderer/Scripts/run_fluid_impacts.py --output D:/QA/FluidImpactLive01 --port 40945
```

输出目录必须全新。路径、端口、客户端缓存、桥 JAR、编辑器和工程可沿用公共脚本参数。固定 FFT 关闭，禁止 `--mc-only` 和 `--with-fft`。除上一节接线外，公共夹具需具备以下入口。

- `args.extra_probe="FluidImpactScenes"` 将 `ue-renderer/Tests/FluidImpactScenes.java` 与 `FluidRippleProbe.java` 一起编译并将 `fluidqa/FluidImpactScenes.class` 打入 QA 模组。主类对 `stage.startsWith("impact")` 调用 `FluidImpactScenes.commands(stage)` 与 `FluidImpactScenes.ready(client,stage,tick)`。后者在客户端检查接收后的方块、实体位置或玩家坐标。Java 场景不使用嵌套类。
- `args.impacts_audit=True` 在 UE 启用 `-BridgeImpactsAudit -FORCELOGFLUSH`，保留公共目录参数 `-BridgeRippleProbe` 与 `-BridgeWaterP2CaptureDir`。设 `mc.Fluid.Impacts 1`、`mc.Water.P3.SurfaceParticles 1`、`mc.WaterFlowMap 2`、`mc.Water.FoamTransport 3`、`mc.Water.Foam 1`。脚本也设置 `args.natural=True` 收集 P3 入口日志。静水且无事件帧必须仍调用 `TickImpacts`，否则无法验证空场和接收下一阶段指令。
- 非 Shipping 构建的审计仅在显式启用且目录有效时轮询 `impact-request.txt`。请求只接受字母数字标签和白名单模式，读取后删除。每帧输出 `ImpactAudit stage=...`。模式 `mute` 在当前审计窗口将四种视觉响应与回落反馈禁用，保留原主波和事件采集，不修改持久配置。此对照验证消费者关闭，切回旧 Niagara 仍需另做总开关对照。

| 阶段 | 实际输入与自动检查 |
|---|---|
| side、top、under | 固定侧视、俯视和水下机位，分别重放盔甲架从 (3.5, 156.875, 0.5) 下落。只接受一次主体入水，记录冠高、可见立体滴、回落时序、水下气泡深度和主波。不同机位是同条件重复试次，不能当成同一帧跨视图对照 |
| disabled | 重复相同侧视下落，要求原接触输入与 P3 正响应存在，同时新增几何、组件、二次反馈与查询为零。按接触后约 0.18 秒截图 |
| item、ceiling | 铁锭自由落水后加一格厚实体顶板，后者必须在客户端观察到实物停在 Y=153。要求前者有飞沫和波动，后者无接触且波高不超过噪声门槛 |
| player、wade | 真实生存玩家从五格高处掉入深池，另在浅池沿 X 方向分八步各传送 0.375 格。分别确认玩家入水与涉水事件。涉水模拟使用离散位置，不能据此评价真实键盘步态 |
| recovered | 清除测试实体并静置，复查有效水域、残波和存量组件回落 |

每次激励前等待安静期并确认中心点为第 0 层原版水。除涉水外每次使用 96 帧、零外力 P3 被动读回。正样本峰值需超过 1e−5 格，低顶对照不得超过 1e−6 格。截图由活动冠带与水滴、水下气泡、飞沫或涉水条件触发。留存 `ue.log`、`mc.log`、各次 `p3*.json`、PNG、`impact-frames.jsonl` 和 `impact-summary.json`。只有全部自动检查通过才生成 `verified.json`。回落计数代表发向 P3 的回调，不能凭中心点混合波读回证明每一次小波被接收。

独立 Java 检查以 JDK 17、1.20.1 client-intermediary.jar 与 datafixerupper 6.0.8 编译通过，javap 确认两个静态入口和单个类文件。首次仅提供客户端 JAR 时缺 com.mojang.serialization.Keyable，补齐真实依赖后通过。实机阶段尚未启动，截图、画面和性能均无本夹具实测结论。

`python -B ue-renderer/Tests/test_fluid_impact_audit.py -v` 已通过 4 组离线日志检查，覆盖正负控制、无效或非有限波高、回落早于飞行、异常层、局部日志尾行与重复轮询。这些输入是合成诊断记录，用于检查判定脚本。
