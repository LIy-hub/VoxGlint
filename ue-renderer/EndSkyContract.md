# 末地黑洞与球心坐标

`BridgeEndSkyContract::FShellFrame` 以玩家位置为底极点。中心是 `PlayerCm + (0, 0, RadiusCm)`。Minecraft 位置以格计，传入 UE 后为 `100 × (MC_Z, -MC_X, MC_Y)` 厘米。

`FBridgeEndSky::GetOptics()` 提供当帧观测数据。天空材质、远景顶点、吸积盘照明与引力透镜共享同一个球心。

| 字段 | 单位与约定 |
| --- | --- |
| `WorldPosition` | 黑洞中心的 UE 世界坐标，单位为厘米 |
| `BrightLimbDirection` | 从观察者指向吸积盘迎光翼的世界单位向量 |
| `WorldDiskNormal` | 盘面在 UE 世界中的单位法线 |
| `EffectiveRsBlocks` | 史瓦西半径，默认 52 格 |
| `DiskKeyColor` | 当前吸积盘配色的场景线性 RGB |
| `PulseStrength` | 无量纲强度倍率，稳态为 1 |

`MPC_McEndShell` 传递每帧球心、曲率、光学及末地黑洞超新星爆发参数（`EndSupernovaEnvelope`、`EndSupernovaDynamics`、`EndSupernovaScale`）。球心拆为高低两个向量，保留远坐标处的定位精度。天空着色器自身计算星空偏折、光子环、吸积盘、双极喷流、星芒、冲击波与星云点亮；`McEndLod.ush` 共享同一冲击波波前驱动 40% 球壳扫光。

末地闪光同步由 Fabric 端采集 Minecraft 26.2 `ClientLevel.endFlashState()` 并通过 `EnvironmentState.skyFlash` 上升沿触发（带防抖冷却），默认开启，可在 Minecraft 的「末地闪光」设置里关闭。开发构建可通过控制台命令 `r.VoxGlint.End.TriggerSupernova` 手动触发。相关 CVar：`r.VoxGlint.End.SupernovaEnable`、`r.VoxGlint.End.SupernovaIntensity`、`r.VoxGlint.End.SupernovaJetIntensity`、`r.VoxGlint.End.SupernovaShellSweepIntensity`、`r.VoxGlint.End.SupernovaDurationSec`。

`r.VoxGlint.End.LensEnable` 默认为 `0`。手动开启时，相机在末地挂载 `Scene Color After DOF` 透镜，`mcue.End.BlackHole.LensStrength` 控制强度。透镜检查目标和采样位置的深度，只对远景地形像素重采样。天空穹顶与整个黑洞均在采样范围之外。
