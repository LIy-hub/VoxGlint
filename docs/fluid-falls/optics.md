# R05 洞穴、逆光与穿帘验收

`fluid/f46ad-optics` 在 F4.6a–d 的 `cb78d06` 上增加 20 个离散机位与状态，复用原来的 `FluidFallsScenes` 及逐帧审计来源。沿用公共 Trial 的 `extra_probe="FluidFallsScenes"`、`falls_audit=True`，需要先合入 F46QA 驱动接线。此分支没有修改公共驱动。原 R04、R06 和 F4.8 使用的 `fallsW8H8` 仍按原命令与确认流程执行。

## 运行

```powershell
python -B ue-renderer/Tests/test_fluid_falls_optics.py -v
python -B ue-renderer/Tests/test_fluid_falls_audit.py -v
python -B ue-renderer/Tests/test_fluid_falls_optics.py --client-plan --output D:/QA/FluidF44/R05-plan
python -B ue-renderer/Scripts/run_fluid_falls_optics.py --output D:/QA/FluidF44/R05-base
python -B ue-renderer/Scripts/run_fluid_falls_optics.py --no-surface --output D:/QA/FluidF44/R05-sheet
```

`--client-plan` 只编译单个夹具类和检查固定命令计划，不启动游戏。其余实机命令在主线重新编译 UE 后运行。F4.6E 接入并生成冲击材质后还可运行以下组合。每次都用隔离的存档副本、GPU 温度守卫及独立 Trial 输出目录，不能复用上一次的结果。

```powershell
python -B ue-renderer/Scripts/run_fluid_falls_optics.py --impacts --mist 2 --output D:/QA/FluidF44/R05-volume
python -B ue-renderer/Scripts/run_fluid_falls_optics.py --impacts --mist 1 --output D:/QA/FluidF44/R05-wisps
python -B ue-renderer/Scripts/run_fluid_falls_optics.py --impacts --mist 0 --output D:/QA/FluidF44/R05-no-mist
```

默认启用旧表面粒子，`--no-surface` 单独关闭该入口。`--impacts` 激活 F4.6E 及诊断，默认雾级别 2，级别 1 只开薄雾，0 关闭雾。勾选 F4.6E 时还要求入水后无活动空气雾体、入湖有气泡记录。级别 2 必须在至少一个空气镜头实际创建雾体，否则缺少湿镜头反例对照。保留失败结果，不降低阈值掩盖问题。

## 复现与审片

- 8 格宽、20 格落差，避开 8 格落差低于局部体积雾 12 m/s 速度门槛的问题。先拍全景，再保持同一相机依次拍顺光、逆光、正午、洞穴天窗、石顶、火把、再开顶、玻璃、实墙和午夜。前后墙与屋顶完整封闭，天窗有两层厚。MC 端核对每条水柱、整面屏障、屋顶、池子、时刻和接收点上方天空光。开放天窗与封闭石顶预期天空光分别为 15 和 0。客户端的天空光只验证输入。
- UE 端用实际太阳方向与视线的点积检查顺逆光，读取主视图 EV 覆盖值、眼位和水介质，逐段核对每一列落点。常规固定曝光仍随天气和潜水变化。专用非 Shipping 视图扩展只在 `-BridgeFallsAudit` 与当前独立目录的 `r05-profile.txt` 同时存在时启用，使用视图族固定 EV100 覆盖。默认 `--fixed-ev 8`，关闭局部曝光和运动模糊。暗部另验可对整套回放使用 `--fixed-ev 4`，不可混用两档截图声称同曝光。未读取最终 GPU 曝光缓冲。
- 从侧后、帘前、帘内、帘后、水面上方、潜入、深水回望、出水到原机位复拍。每次截图前后须有稳定且时间分开的完整审计，允许不相关修订更新，但接收方与来源必须在同一快照，区间内落点 ID 不变。落点位置改变或渲染端镜头未到位均拒绝。
- 打开输出的 `r05.html`，点击任意缩略图查看原始 PNG。先对照天窗、石顶和再开顶，检查岩顶后有无发亮烟柱。对比无屏障、玻璃和实墙，检查主芯透射、薄边、雾与雾重复叠加。穿帘时检查全屏白闪、介质切换、出水残影、气泡和岩壁透视。相同机位再对照关闭雾与关闭粒子的版本。亮度变化和组件计数都不能证明遮挡正确。
- 默认每个状态采样 3 张，可用 `--burst 1..12` 调整。输出是稳态关键帧和短串截图，未覆盖两个机位之间的每个渲染帧，无法排除瞬时闪烁，也不提供滑动镜头的视频或 GPU 帧耗时。成功写出的 `r05-structure.json` 只记录结构检查通过，视觉验收始终为待审。
