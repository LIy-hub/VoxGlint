# F4.7 区段目录与域构建的 UE 自动化

## 集成和复现

`BridgeFluidProfileScaleTest.cpp` 基于 `0236e01`，需先集成 F4.7 的 `BridgeFluidTable.h` 和 `BridgeFluidTopology.h/.cpp`，包括 `WavePreset`、`ProfileMode`、`ProfileArea`、`MatchProfiles` 和 `AcceptsWaves`。原基线缺少这些接口。测试不读取玩家配置，不改默认开关。

集成后编译 Development Editor，在编辑器自动化面板运行 `MinecraftUEViewer.SceneLifecycle.WaterGrid.FluidProfileScale`。也可从仓库根目录用对应的已编译编辑器执行以下命令。

```powershell
$editor = 'D:/Program Files/Epic Games/UE_5.8/Engine/Binaries/Win64/UnrealEditor-Cmd.exe'
$project = (Resolve-Path 'ue-renderer/MinecraftUEViewer.uproject').Path
$report = Join-Path $env:TEMP ('FluidProfileScale-' + [guid]::NewGuid())
& $editor $project -unattended -nop4 -nosound -nullrhi -stdout -FullStdOutLogOutput `
    '-ExecCmds=Automation RunTests MinecraftUEViewer.SceneLifecycle.WaterGrid.FluidProfileScale' `
    '-TestExit=Automation Test Queue Empty' "-ReportExportPath=$report"
```

验收需同时确认测试名匹配、自动化结果成功、信息记录中有 20 行规模对照和 21 行重载序列。搜索 `ProfileScale inputRegistered=` 与 `ProfileScale reload=`。仅有进程退出码无法证明测试已加载。

## 输入与预期

一个区段固定 100 个面。单域为 10×10，双域为同一水平位置上下两个 10×5，块高度分别为 12 和 4，四角高 56/64。五种“注册输入数 / 可见数”是 1/1、10/1、10/10、100/1、100/100。只有可见 ID 进入区段尾部。单 ID 用一个稀疏区间，其余按面交错使用密集索引。注册数只是与 Java 对照的场景标签。UE 接口看不到未上行的注册项。仅注册三个对照投喂相同内容，无法独立验证 Java 是否裁去了不可见项。

规模行使用相同外观和 motion 的合成别名。为隔离身份数量这个变量，列消息独立指定相容组。先令两层都属于原版水组，用高度和页隔开，再让两层分别属于非水组 2、3。这是协议边界的受控输入，不代表真实模组注册表会把这些别名绑定到原版水。每组五行逐字节比较速度页，并比较连通性、活跃索引和数组容量。

| 预期条件 | 行数 | 水求解单元 | 水有向边 | 蜂蜜响应面 |
|---|---:|---:|---:|---:|
| 单域水组 | 5 | 100 | 360 | 0 |
| 双域水组 | 5 | 100 | 340 | 0 |
| 单域或双域非水组 | 10 | 0 | 0 | 0 |
| 混合场景，蜂蜜增强开启 | 16 | 50 | 170 | 20 |
| 混合场景，仅关闭蜂蜜源 | 5 | 50 | 170 | 10 |

混合场景每行前五面依次为蜂蜜源、流动蜂蜜、同组未知 ID、异组同名 `other:honey`、MI 原油静态代理，后五面是无目录项的原版水。静态代理输入全高、零流速、无湿列。刻意给湿列双向开口，检查跨组、跨层和同组不同响应之间的封边。先发布一版，再在同一拓扑上重载 20 次，每次轮换目录，五次单独关闭 `create:honey` 分别落在不同短索引。按 `enhanced=false` 已解析的中性捕获资料投喂，旧湿列同时撤销。恢复时该列需要新历史，流动蜂蜜和原版水保留原历史。

另查修订错位时旧网格和速度不可用、移出窗口和全局响应关闭后缓存不得继续生效、全干清空与显式释放。稀疏和密集两种表示都检查越界引用、非法 ID、未协商外观和缺少所需材质位，分别走只校验和实际生成目录的解析路径。

## 记录口径和证据边界

- `entries` 和 `tableCapacityB` 取自 `FTable::Parse` 生成的 Profiles 条目数和容量乘元素大小。逐面调用 `Find`，在租期内核对实际槽位、原始层、族、外观和响应。短索引及字符串不会作为长期身份传给域。
- `snapshotB` 包含上下层和修订数组，`faceB` 是面批次数组。列扩展由 `FChunk::Decode` 读取，调用 `MatchHistory`、`MatchProfiles`、`Get`、`Edges` 及 `AcceptsWaves`。私有网格解码和地形驻留提取不在本测试入口内。直接提供已量化面几何与强度，把解析得到的响应交给拓扑。未核验实际采集、原始顶点、材质像素、motion 乘法或真实 MI 模组。
- `domainB` 包含 `BuildDomain` 返回后求解单元向量的容量与 Slots、Levels、Slopes、Revisions 四个数组。`fieldB` 是 M0 求解及 `Pack` 后 Packed、Connectivity、Active 三个数组的分配量，分别另记元素数。预期前两项各为 18,432。主动调用构建以验证排除规则，即使零水单元也会分配两页。每面还用 `Sample` 和 `Velocity` 验证读回。
- 计数只覆盖指定 CPU 容器，不含映射容器、构建中已释放的临时数组、分配器开销、GPU 资源或进程峰值。显式重置不证明最后一个消费者自动退出。生产调度和按需分配由 F4.8 单独验证。20 次重载是同步替换，未运行并发队列、租约回收、断线重连和真实资源包热重载。
- 本分支仅做源码核对和轻量 Python 检查，独立核算了上述组合数、有向边和响应数量。表中为预期值。尚未编译或运行 UE 自动化，未测任务数、上传、绘制、显存、CPU/GPU 时间、整帧耗时或重建成本。
