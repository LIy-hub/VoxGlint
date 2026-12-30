# F4.6a–d 水柱、宽瀑布与喷泉

此目录记录分支 `fluid/f46ad` 的模块、接线约定和独立检查。基线为 `b0d7da6`。运行时还依赖主工作区的 F4.4 已提交面与水列关联、`BridgeFluidFrame.h`、气泡柱只读入口和下述材质接线。独立工作树只提交本模块，不能单独构建为可运行的 UE 客户端。

## 已实现的边界

- `BridgeFluidFallsModel.h` 在公共部分保存来源相容组与区间，对同列同组的重叠或相连记录取并集。每个区段只能证明自己拥有的 16 格。上下各 16 格的编译快照用于约束端点，不能填补未加载区段。区段令牌由 `FTopology.Committed` 随同批次管理。
- 水适配入口解码 16 B 水面记录。只收未配置专用外观的下落侧面，以 0.001 格内缩判断来源列，不靠正反面法线猜归属。原版水组号、落差标定与气泡响应在 `BridgeFluidFalls::Water` 内。面与水列两端均须通过 `FTopology.Get` 校验，组号、液面高度、唇口落差和朝向接收池的湿边必须匹配。有效流速来自当前帧的 `Velocity` 回调，活动区外只能取采集方向和强度估算。未改变 Minecraft 湿区、液位、碰撞、协议或岩浆路径。
- 接收面取柱脚同高或紧接下层的正交相邻自由面，要求共享边两个角均有满高水面证据且未被标成遮挡。水柱自身下方的池面可能被遮挡，因此事件放在已验证池面上，距柱脚共享边 0.25 格。层号为该列实际槽位。水面失效、换组或卸载后撤销落点，不跨墙寻找替代池。
- `FContact.SourcePosition/SourceGroup/SourceLayer` 标识已验证的水束唇口或气泡柱底部，`Position/Group/Layer` 标识命中的水面。两个端点分别核对后，`SourceRevision` 与 `Revision` 记录同一帧快照修订。每个连续源有稳定 ID，中断后再次开放时换 ID。宽水幕需要唇口、方向、接收边与高度连续，每米来流只贡献一次。多束命中同一个接收格时，保留排序后的首个真实来源作为代表，按强度混合接收位置和入射速度，总强度封顶 1.65。
- `McFluidFalls.ush` 仅在已有 SLW 水材质上修改唇口高光、水幕流纹、卷气和泡沫。起速为 1.6 格/秒，视觉加速度为 8 格/秒²，速度封顶 15 格/秒。达到上限前用沿程飞行时间，达到上限后按绝对世界高度延续相位。加速段短于 16 格，跨编译快照不会从零重新起相位。横向条纹沿世界坐标连续。没有可靠净空和公共边细分数据，因此保留原方块轮廓，厚薄是光学近似，未做唇口几何外抛或缩窄。
- 高处水源和装饰水盘分别按各段实际落差处理。气泡柱复用现有真实记录，顶部要有匹配的自由面，额外使用可用的体素遮挡证据。上行与下行给出不同的带符号竖直速度。现有水下气泡仍归原组件所有。
- 未发现真实水喷嘴模组输入。`BridgeFluidFallsNozzle.h` 只提供 C3 适配参考和 CPU 轨迹夹具。要求明确来源、组号、位置、速度、半径、世代、序列、启停、时效与绘制所有权。保留各次发射时的独立状态，按 1/60 秒分段扫掠，顶点处切段，重力弦高补到扫掠半径，每次调用最多 512 段。命中未知、异种或顶板后立即停止。按场景、目标格、高度、组、层、修订和 50 ms 窗口合并。没有向游戏注入射流，也没有注册模组协议。

## 主线接线

1. 在 `BridgeFluidTopology.h` 和定义解码结果的头文件引入 `BridgeFluidFalls.h`。`FFlowFace` 保持既有布局顺序，在 `Drop` 之后追加 `uint8 Blocked = 0, Impact = 0;`。正向自由面记录末尾写 `WaterRecord[12],WaterRecord[7],WaterRecord[13]`。在 `FTopology` 增加 `TMap<FIntVector,BridgeFluidFalls::FSection> Falls;`。每个区段解码结果增加 `BridgeFluidFalls::FSection Falls;`。
2. 在 `BridgeMesher.cpp` 已验证水面记录、已计算局部坐标和法线、尚未推进 16 B 指针时，调用下列入口。按当前场景已协商能力限制新增采集。随原有 `Faces` 在同一提交批次执行 `Falls.Add(Section,MoveTemp(Data.Falls))`，空段、卸载、区段移除与世界重置同步清理。中段可能没有自由顶面，务必独立于 `Faces.IsEmpty()` 判断。

```cpp
if (!Profile && Flow == 2)
    BridgeFluidFalls::Capture(Result.Falls, Positions, Normal, WaterRecord);
```

3. Viewer 持有 `BridgeFluidFalls::FState FluidFalls;`。每次水列、相关区段、气泡柱、遮挡或配置变更都应使 `FFrame.Revision` 失效。切换场景和禁用时调用 `FluidFalls.Reset()`。在原瀑布搜索处调用以下入口。输出追加到本帧事件数组。旧搜索和新搜索每帧只能运行一个。未协商关联或增强关闭时，沿用原路径，不保留新源。粒子组件提供 `GetColumns() const` 返回只读列映射。

```cpp
FluidFalls.Gather(Frame, WaterParticles.Get(), Limit, Contacts);
```

4. P3 在实际接收层按秒施力。保留已有分档上限 8、12、16。瀑布读取 `Radius`、`Strength` 与向下入射速度，按世界位置错开脉冲。气泡只在已确认自由面给出小幅翻涌或下陷，按 `Velocity.Y` 正负区分，不生成瀑布雾。F4.6E 复用同一批接触，不能重复注入 P3。扫描缓存按场景、修订、整格相机位置和档位上限失效。距离上限 48 格，最多收 16,384 条近场区间和 1,024 个候选。现有缓存只持有当选的连续源。
5. 水材质增加默认 0 的 `WaterFluidFalls` 标量，传递为 `Falls`。在 `McWaterP1.ush` 的 `McWaterRelativeMC` 后包含 `/MinecraftUEViewer/Private/McFluidFalls.ush`。以下是各调用位置，均放在原有角色和禁用判断之后。材质脚本需给 `McWaterP1Air` 补 `Clock`，调试调用可保留原参数默认值。水幕泡沫由这里着色，池面泡沫继续由 F4.5 处理。新逻辑只接可验证的水路径，不给未知组和熔体套用。

```hlsl
// McWaterP1Motion
if (Falls > 0.5 && Mode.y > 1.5 && Mode.x > 0.5)
    return McFluidFallsMotion(P, Strength, Clock);
// Add to the horizontal flowing lip result, only with Drop.x > 0.5.
if (Falls > 0.5 && Mode.x < 0.5 && Mode.y < 1.5 && Drop.x > 0.5)
    Motion += McFluidFallsLip(P, Flow, Strength.x, Drop.x, Clock);

// McWaterP1Air
if (Falls > 0.5 && Mode.x > 0.5 && Mode.y > 1.5)
    return McFluidFallsAir(P, Strength, Clock);

// McWaterP1Foam
if (Falls > 0.5 && Mode.x > 0.5)
    return McFluidFallsFoam(P, Strength, Clock);
```

## 独立验证

在仓库根目录运行 `& .\ue-renderer\Scripts\Test-FluidFalls.ps1`。本轮使用 MSVC 14.44.35207、C++20、/O2 /W4 /WX 和 Windows SDK 10.0.26100.0 DXC 的 ps_6_0。脚本生成 `ue-renderer/Intermediate/FallsStandalone`，本次两份输出另存于本目录。再次运行后两份 CSV 均逐字节一致。

| 检查 | 本次结果 |
|---|---|
| [区间和冲击标定](FluidFalls.csv) | 32 个负坐标起点 × 128 个长度的区间并集通过。1、3、8 格宽各测 1、3、8、20、48 格落差。宽度列按单位入流乘算，只验证强度预算。真实宽度识别由 UE 自动化另测 |
| 删中段、岩台截断、堵边、异组、换回、饱和深度、单角相接 | 负例均拒绝，恢复同组后正例再次通过。5,001 个沿程点验证飞行时间单调和截断相位误差小于 10⁻⁶ 秒 |
| 上行、下行、加盖、缺一层、旧柱底、异组气泡柱 | 独立响应检查通过 |
| [喷嘴](FluidFallsNozzle.csv) | 起点 Y=1，竖向初速 9.81 格/秒，顶点 Y=5.905。首次接触 2.092493 秒，解析值 2.092557 秒。加顶板后首次接触 0.223825 秒。另验对喷、转向、停泵、迟到、换场景、失配、窗口与聚合上限 |
| 独立像素着色器 | DXC 编译通过，DXIL SHA-256 为 `5554D8E47BABE5763521448535FBC0191B533233506FE6172F51182B99A687FD`。测试入口提供局部坐标辅助函数，未验证 UE 材质排列、Cook 或实际画面 |

## 尚待联调与限制

- UE 自动化测试为 `MinecraftUEViewer.SceneLifecycle.WaterGrid.FluidFalls`。覆盖三格水幕跨 X/Z 和三段 Y、反向面、上下层、撤销中段、同坐标更换来源与接收组、延迟修订、重新开放 ID、关闭和失去协商。此分支未启动 UE 或实机。
- 对 R04、R05、R06、R09 用 `-BridgeFallsAudit` 核对每次重建的区间、缺端点、缺唇口、缺池面、宽度、来源和接收层、修订与事件 ID。审计只在非 Shipping 构建可用。正式计时关闭审计，使用 `MinecraftBridge_FluidFalls` 与 `MinecraftBridge_FluidFallsRebuild`，另测 P3、透明材质、渲染线程、整帧与显存。未做 GPU 帧耗时判断。
- 未捕获侧面的完全遮挡段、没有可用顶面的唇口、齐平且无法判断归属的侧面、深度饱和后无法确认柱脚再下一格是否有同源水等情况只保留基础表面。特别是超过 31 格的长瀑布落入已有源水池时，如果接收面比最低下落格低一格，当前证据不足以发出该事件。未认定干地飞溅、半砖与透明盖板的完整覆盖。气泡列本身没有网格令牌，更新须触发公共修订，不能据此宣称不同队列已经原子同步。
- 尚无录像或实测支持默认启用。水体视觉验收后再按 7.5.1 评估熔体，当前没有新增岩浆行为。

## R04、R06、R09 实机夹具

`ue-renderer/Scripts/run_fluid_falls.py` 复用主线的 `run_fluid_ripple_live.Trial`，在独立存档副本上运行。保持 1.20.1 Fabric、Create、High、1600×900、关闭 FFT 的正确性设置。额外日志、被动 GPU 读回、截图和限帧使这一轮不能充当性能样本。全程只在小范围构造水源、池床、闸门和底块，水柱下落和气泡柱转换由 MC 自己推进。

### 入口约定

- Python 传 `args.extra_probe = "FluidFallsScenes"` 和 `args.falls_audit = True`。主线 `prepare` 将同目录 `FluidFallsScenes.java` 与 `FluidRippleProbe.java` 一起编译并将两个类打入探针 JAR。`Trial.launch_viewer` 收到该开关时添加 `-BridgeFallsAudit -FORCELOGFLUSH`，在现有 ExecCmds 中追加 `mc.Fluid.Falls 1`。未指定附加探针时沿用原用例，避免其他脚本依赖未打包的额外类。
- Java 类为 `fluidqa.FluidFallsScenes`。仅在阶段名以 `falls` 开头时调用 `public static String[] commands(String stage)` 和 `public static boolean ready(class_310 client, String stage, int tick)`。tick 在收到请求时归零，服务端批次执行完成后，每次 END_CLIENT_TICK 加一。客户端至少等待 20 tick，每 4 tick 复核方块、液位、气泡方向和相机。沿用原有 start、build、quit，失败时保存最近的 `*.falls-blocks`。
- 运行时的 `FluidFalls snap=…`、`FluidFall snap=…`、`FluidFallsEnd snap=…` 为一份完整快照。每次重建和启用审计后的每 0.5 秒输出一次。零事件也要有起止行。脚本从 Java 确认之后的日志偏移开始读，要求相机到达、事件数匹配，并在相同场景至少间隔 0.4 游戏秒再次确认同一组 ID。来源、接收、层、相容组、修订、纵向速度、落差、跨段数、深度与强度均参加检查。夹具之外的自然地形事件留在原始日志里，触及事件上限时不把缺席当作通过。

### 矩阵与输出

| 阶段 | 真实输入与检查 |
|---|---|
| fallsW{1,3,8}H{1,3,8,20,48} | 15 组俯侧视，柱脚格 Y=151。宽水幕跨 X=0，接收面跨 Z=0，48 格跨四个编译区段。每个有效宽度格只有一个事件 |
| fallsSide、fallsWall、fallsOpen | 三格宽八格高的同一水幕，转侧面、封闸、拆闸。侧视保留 ID，封闸后清空，拆闸后重新分配 |
| fallsReroute、fallsOff | 同批次停旧水源并开启右侧预留水池上方的新源，随后断水。只允许新池出现持续源，断水后不强求既有波瞬间归零 |
| fallsFoot | 8×48 全景后靠近柱脚补读 P3。高处或远距拍摄不把域外全零当作无扰动证据 |
| fallsCascade、fallsTrayGone | 两级装饰水盘，8 格和 6 格分别命中，拆除中层水盘后改为 14 格直落，原中层撞击和下一级水源均须消失 |
| fallsBubbles、fallsCap、fallsSwap、fallsStop | 灵魂沙上涌、岩浆块下吸、封顶一侧、拆顶并调换底块、去除两底块。方向、落点、ID 和停止状态逐项检查 |

命令示例均在仓库根目录执行。实机运行前完成主线接线与编译，指定全新输出目录。

```powershell
python -B ue-renderer/Tests/test_fluid_falls_audit.py
python -B ue-renderer/Tests/test_fluid_falls_audit.py --client-plan --output ue-renderer/Intermediate/FallsPlan
python -B ue-renderer/Scripts/run_fluid_falls.py --output D:/QA/Falls-Run01
```

附加 `--falls-smoke` 时保留 1×1、3×8、8×48 和全部编辑、侧视与气泡柱检查，共 15 个阶段。完整模式共 27 个阶段。每阶段记录 MC 端确认的方块文本、相机、UE 事件、24 帧 P3 被动读回 JSON 与 PNG 截图哈希。近场有效源要求至少一个接收点超过原探针噪声门槛。远景对照不据此断言所有注入均有效。已完成的阶段写入 `falls-progress.json`。首个结构或读回错误会尝试留存失败帧并写 `falls-failure.json`，全程检查通过后才写 `falls-verified.json`。自动检查只能判断结构、时序和一定范围内的波场响应，画面质量仍需逐镜头复核。

### 本轮夹具验证

2026-12-28 使用 JDK 17、现有 1.20.1 Fabric intermediary 客户端和同版本库编译独立 `FluidFallsScenes`，仅执行离线命令枚举。共 27 个阶段、152 条命令，逐条核查编辑范围、单次填充上限、相机参数、每阶段一次传送，以及未预填下落液位或气泡柱。四组 Python 离线测试全部通过，覆盖完整与快速矩阵、日志分片与截断、重复事件、相容组和修订错误、跨段数与速度异常、气泡反向、封顶及空场误判。这些结果不证明游戏已执行命令，也不证明渲染端已经产生相应事件。实机截图、P3 和接线后的整体验证留给主线统一运行。
