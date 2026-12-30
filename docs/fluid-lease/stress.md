# F4.8 连续新世界压力回放

本回放验证水的 P3 波场、泡沫年龄和流向。运行端是 Windows、非 Shipping UE、Fabric 1.20.1 加 Create。默认 High、24 FPS 上限，FFT 关闭，流向开启，泡沫输运 3，租约逻辑上限每视图 84 MiB。只用于正确性。同步探针、截图、审计日志会扰动帧耗时。

## 集成

先合 F4.5、F4.6a–f 和 F4.8 的独立文件。共享 `run_fluid_ripple_live.py` 需支持 `extra_probe="FluidFallsScenes"`、`falls_audit`、`lease_audit`、`natural`、`flow_map`、`transport`。复用 `FluidRippleProbe` 的 start、build、drop、away、quit 及 `FluidFallsScenes` 的 fallsW8H8，无新增 Java 接口。没有把合并中的共享驱动复制进分支。

若主线尚未合入共享代码，原 `fluid-lease.patch` 排除旧交互段，其余按下面顺序接入。已合入相应改动时跳过该步骤。复审时 stage-f 已含 review/02、03 的交互修正。review/04 最后一行上下文因增加 `!ImpactFX.IsEmpty()` 失配，使用 `-C2` 保留新参数。05 只补充审计，未改变运行开关、预算或协议。

```powershell
$patches = 'D:/QA/FluidF44/F48'
$skip = '--exclude=ue-renderer/Source/MinecraftUEViewer/Private/BridgeWaterInteractions.cpp'
git apply --check $skip "$patches/fluid-lease.patch"
git apply $skip "$patches/fluid-lease.patch"
git apply --check -C2 "$patches/review/04-lease-after-stage-f.patch"
git apply -C2 "$patches/review/04-lease-after-stage-f.patch"
git apply --check "$patches/stress/05-audit.patch"
git apply "$patches/stress/05-audit.patch"
```

## 运行

```powershell
python -B ue-renderer/Tests/test_fluid_lease_stress.py -v
python -B ue-renderer/Tests/test_fluid_lease.py -v
python -B ue-renderer/Scripts/run_fluid_lease_stress.py --stress-rounds 1 --output D:/QA/FluidF44/F48/stress-smoke01
python -B ue-renderer/Scripts/run_fluid_lease_stress.py --output D:/QA/FluidF44/F48/stress-live01
```

输出路径必须未使用。每次运行只启动一个 UE 进程，沿用 Trial 的 GPU 温度守卫，达到 80 ℃、遥测停更超过 16 秒、进程异常退出或桥接失败终止。等候客户端退出、探针、截图及下一次连接时也执行守卫。检测到别的渲染器或端口被占用直接退出。只管理当前脚本启动的子进程。

## 覆盖与判据

1. 默认 20 次跨世界转换，使用 21 个 JVM、21 个独立存档和同一个 UE 进程。以 1.20.1 存档元数据为模板，生成种子各异的平坦世界，清除玩家和计划事件，不复制任何旧区块。Trial 自身准备的 Ripples 副本保留作输入记录，启动命令改指 Lease00 至 Lease20。确认每个新连接、共享映射、干净退出、生成的区块、保存后的名称、种子与生成器。场景号可在新 JVM 中重复。资源包重载、同世界瞬移或重新启动 UE 不能代替重连。
2. 空场要求连续两份 UE 审计在池子坐标，湿区块、流向、瀑布和任务均为空。建池后被动检查两层、蜂蜜与隔墙，再注入一次单帧探针，要求第一帧双页波峰、RT 冷清零和无串层。停止注入后要求同一代次连续三次能量达标、休眠停算、GT 与 RT 均归还。
3. 数据包在真实投落左池物品后的首个服务器 tick 镜像一枚到右池，两个物品均在 60 tick 时清理。拒绝少于或多于两次入水、相同实体 ID、未唤醒、左右任一无波峰、穿墙穿层。探针只读 90 帧。
4. 在 8 格宽、8 格落差瀑布下验证真实方块、8 个独立落点及跨区段拼接。至少保持 6.5 模拟秒，要求落点 ID 保持、每次采样不少于 8 个落点脉冲、RT 推进且无休眠或重置。随后远移至 (320.5,199.5,320.5)，检查原点四区块、两张表面缓存、CPU 流场、流向纹理及局部波场归还。
5. 客户端正常退出，要求 UE 断线记录、场景撤销、GT/RT 同代次归还、无未清读回及后续调度。有一份未归还记录就停。再开新客户端，在同坐标重复空场、静池与首脉冲验证。最后一次重入后直接退出，覆盖未经过远移的回收路径。

## 证据边界

- 每轮写入 `LeaseNN/leases.json`、`world.json`、客户端日志、确认文件和瀑布记录。探针与 PNG 使用本轮唯一前缀。全局保留 `ue.log`、`gpu.csv`、`new-worlds.json`、逐轮 `stress-progress.json`。仅所有轮次和末次断线均通过才写 `stress-verified.json`，仅 20 轮标为 `full=true`。
- `logical_peak`、`history_peak` 是租约工作集估算及历史上限。`sleeping_peak` 是允许短时复用的 A 与表面。`reserved_maps_after_disconnect` 是容器预留空间，和活动元素分开。`clears_bytes` 统计波场 A 冷分配及扩层迁移的显式清零字节，不包含着色器内部覆盖写、每帧施力或所有 GPU 资源。`first_us`、`pair_us` 和 `max_return_us` 是 GT 记录至 RT 处理的时间差，不能解释为 GPU 完成时刻。
- `owned=0` 只证明本扩展的已审计引用撤销。显卡全局占用和 UE RSS 在断线后单独留样，受驱动、进程缓存和其他应用影响。未统计驱动对齐、完整在途生命周期、材质外部持有、其他模块任务和显存池内部空闲量。不能据此声称显存无泄漏，也不能替代独立性能测试。
- 本次已用 Python 检查正常与故障日志、21 个合成存档、真实 1.20.1 元数据往返及补丁组合。没有运行 UE、MC、Gradle 或压力渲染，真实新世界加载、持续连接和 GPU 回收仍待主线验收。
