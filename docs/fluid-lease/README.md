# F4.8 局部波场租约

2026-12-28。分支 `fluid/f48` 从 `b0d7da6` 建立。默认 `mc.Fluid.Leases 0` 沿用定时活动窗，不派发检测着色器。启用值为 1。改动仅涉及观察端的水面模拟，没有 MC 方块、协议和原有默认开关变动。

## 接线

独立文件位于本分支。共享入口按约定单独提供补丁，避免覆盖同时编辑的 F4.5。请在 F4.5 代码进入主工程后合入本分支，再从主工程根目录检查和应用以下两份差异。若 Trial 已接入同名选项，跳过第二份。

```powershell
git apply --check D:/QA/FluidF44/F48/fluid-lease.patch
git apply D:/QA/FluidF44/F48/fluid-lease.patch
git apply --check D:/QA/FluidF44/F48/fluid-lease-driver.patch
git apply D:/QA/FluidF44/F48/fluid-lease-driver.patch
```

第一份仅改 `BridgeWaterSim.h/.cpp` 和 `BridgeWaterInteractions.cpp`，适用的 F45 文件按 LF 规范化后的 SHA256 前缀依次为 `47b22912dc91e375`、`f88aeb713d6aac4c`、`6ecaa34806fb14f1`。依赖 `BridgeFluidMaterial.h` 的 `BridgeFluid::RestoreTexture`，保留 F4.5 的 GrowingAge 复制逻辑，释放时也撤销 GrowingAge 引用。使用 Frame.TransportGroup 作为当前水适配层身份，独立于平流开关。第二份只改实机 Trial 的启动参数。共享入口新增 bClearHistory 后，旧补丁上下文检查失败，现已重生成。两份已对相应快照执行 git apply --check。后续共享文件继续修改时需复核上下文。

`BridgeWaterGrid.cpp` 的所有权留在主线。水纹或平流等任一消费者存在时应保留已验证的流场。最后消费者退出时先恢复 WaterFlowField，再释放 WaterFlowTexture 和 FluidTopology.Flow 的三组数组。初建或恢复后须在公布就绪之前从有效快照重建。建议在 Grid 记录 Packed、Connectivity、Active 实际分配与单次上传字节。波场的 RT 只借用当前流场和拓扑，单独退出不会销毁别的消费者仍需的流场。

## 生命周期

- GT 在首个真实脉冲、探针脉冲或持续输运出现的同一更新内进入 live。无输入时转 drain，继续推进 P3。每 0.25 个模拟秒至多一次非阻塞检测。一次检查覆盖整个有效窗口和两个页面，每组 8×8 归约，最后异步取回一个 32 位掩码。仅在 IsReady 后读取，最多一份在途。暂停不累积检测时间，不使用 Flush 或 Wait。
- 活动阈值暂取绝对波高 0.5 mm、垂向速度 3 mm/s、泡沫覆盖 0.001。掩码 1、2、4 对应三项超阈，8 表示非有限数或读取失败。连续三次均低于阈值才 sleep。旧代次结果无权停止新活动。真实运动中不运行检测。睡眠期间不派发波场，保留 A 与表面最多 0.75 个模拟秒供突发复用，重新唤醒时清历史。最后消费者退出、世界重置或关闭租约时直接退还资源，不等待冷却。
- RT 使用 RDG 创建与抽取唯一跨帧 RG16F 状态 A。B、施力、解析、年龄输出和检测掩码均为图内临时资源。材质需要的表面和年龄由 GT 的 UTexture 强引用持有。退还时按材质默认值解绑，两侧都放弃引用。RDG 和 RHI 管理尚在途的工作。审计中的 owned=0 只证明扩展已解除相关引用，不能证明驱动立即归还显存。
- 活跃时仅扩层，禁止穿越单双页边界时反复缩容。视图级别按场景、相容组、拓扑模式、尺寸和切镜决定历史失效。位置、局部换组、同坐标修改及跨页身份仍由 F4.5 的拓扑快照与历史校验处理。不得把页码当作物理层。该版本按已有近场窗口和层调度，活动时仍计算整个 P3 域，没有引入按湿格间接派发。

## 预算与证据

逻辑纹理预算上限按最大受支持档位取 84 MiB，作为单视图分配保护。实际性能目标仍按施工方案第 6.4 节另验。超限先去掉可选年龄，再拒绝该次模拟并记录原因。未估算驱动对齐、在途帧、临时分桶、UObject 生命周期、FFT 或别的视图的费用。

设 N 为每页边长平方乘页数。状态 A 与表面合计 12N B，可选年龄 2N B，旧拓扑 2 MiB。临时 B、施力和解析共 16N B，年龄输出 2N B，检测掩码 4 B。借用的当前拓扑 2 MiB、流场 288 KiB 纳入工作集估算，统计全局总量时不可与拥有者重复相加。扩层峰值另含旧单页 A、表面及年龄。

```powershell
./ue-renderer/Scripts/Test-FluidLease.ps1
python -B ue-renderer/Tests/test_fluid_lease.py -v
```

两次独立 MSVC C++20 /W4 /WX 验证与 DXC cs_6_0 /WX 编译通过。最终 DXIL SHA256 为 `6AF6F5514A498F9E8CED308F531443D8D8811CF5C051C33252673433E9A6D9A3`。三档各 12,000 步合成输入均触发 250 次脉冲、50 次扩层、100 次回收，未丢输入。另验迟到读回、暂停、预算削减、非法层数、未知组、换组及重置。原始计数见 [policy.csv](policy.csv)。四组 Python 离线测试覆盖缺失读回、旧代次、静默调度、超预算、首脉冲、扩层误清零和未释放。这里只验证策略与日志判断，没有启动 UE、MC 或性能测试。

## 实机验收待运行

主线编译后执行 `MinecraftUEViewer.SceneLifecycle.WaterGrid.FluidLease` 自动化，再分开运行以下正确性回放。

```powershell
python -B ue-renderer/Scripts/run_fluid_lease.py --output D:/QA/FluidF44/F48/live01
python -B ue-renderer/Scripts/run_fluid_lease.py --lease-transport --output D:/QA/FluidF44/F48/live02
```

沿用隔离的 Fabric 1.20.1 + Create 存档副本。检查初始单帧脉冲、静默检测、睡眠回收、真实掉落实体唤醒、瞬移与重载、三轮叠池边界往返、迁移后的有效波峰和错层泄漏。可选模式再检查流场与泡沫年龄在旧定时窗过后仍有消费者。切层镜头的上、下层观测点放在域内的半格重叠带，避免域外全零形成假通过。每阶段保留原始日志、探针结果和审计 JSON。仅全程通过才写 lease-verified.json。试验中存在强制刷日志、截图及 P3 测试探针同步读回，不得用作性能数据。正式性能采样须关闭这些探针并另测 GT、RT、GPU、帧耗时和显存。
