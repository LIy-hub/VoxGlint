# 末地球冠远景

玩家脚下是球壳的底极点。全部 LOD 顶点用同一个球面公式，顶点距球心为 `R - h`，其中 `h` 为相对底极点的高度。极角在距玩家 120 到 720 格的区间用 Hermite 曲线起步，起点斜率为 0，终点接上原始距离对应的极角及斜率。水平顶面的顶点法线按同一极角转向球心。

32×32 区块的渲染瓦片共用一个材质实例，每个瓦片提交一组静态网格。渲染线程根据源网格的局部范围、当前极角和顶点高度求投影 AABB，再对当前视锥剔除。主岛、外围约 1000 格的虚空带以及外岛沿用原始 Minecraft 距离。球冠顶缘上方是末地星空和位于球心的黑洞。

球冠极角按 `acos(1 − 2 × coverage)` 计算。Minecraft 的有效视距 2–32 区块映射到 3072–4128 格的远景显示距离。显示距离变化至少 16 格时更新自适应目标半径。4928 格的种子窗口由后台生成和打包，接近窗口边缘时预取，已有瓦片保留到新数据提交。球心、黑洞、材质和视锥剔除使用同一帧的半径。

默认占比 40% 时，极角上限约 78.46°，底极点看向顶缘的仰角约为 39.23°。如果半径钳制使球冠超出可用 LOD，就在已加载范围内结束淡出。淡出从有效极角的 72% 开始，`DitherTemporalAA` 随 `fade` 降低覆盖率，底色、镜面强度和自发光乘以 `pow(fade, 1.5)`。活区块按源区块列取得绘制优先权，远景材质也避让弯曲后落入实景范围的片元。

在 Minecraft 的「视频设置 → VoxGlint → 天空与天气 → 末地」可分别切换球壳远景、自适应球壳半径、外圈渐暗和远景地形透镜。球壳远景和透镜默认关闭，自适应半径和外圈渐暗默认开启。关闭外圈渐暗后，岛屿仍按原有的覆盖率淡出。开关实时生效，随实例保存，切换画质预设时保留。

| CVar | 默认值 | 用途 |
| --- | ---: | --- |
| `mcue.End.Shell.Enabled` | 0 | 显示末地球壳远景 |
| `r.VoxGlint.End.AutoShellRadius` | 1 | 根据有效视距自适应半径 |
| `r.VoxGlint.End.MinShellRadiusCm` | 150000 | 自适应半径下限，单位为 UE 厘米 |
| `r.VoxGlint.End.MaxShellRadiusCm` | 800000 | 自适应半径上限，单位为 UE 厘米 |
| `mcue.End.Shell.Radius` | 300000 | 自动半径关闭时的固定半径，单位为 UE 厘米 |
| `mcue.End.Shell.NearFlatRadius` | 12000 | 极角起步的水平距离，单位为 UE 厘米 |
| `mcue.End.Shell.FullBendRadius` | 72000 | 极角恢复线性增长的水平距离，单位为 UE 厘米 |
| `r.VoxGlint.End.ShellCoverage` | 0.4 | 球冠占整球表面积的比例 |
| `r.VoxGlint.End.FadeStartRatio` | 0.72 | 外围开始淡出的有效极角比例 |
| `r.VoxGlint.End.RimDarkening` | 1 | 淡出时同步压暗外围岛屿 |

程序化地形继续使用世界种子。提供方可用 `ReplaceExploredColumn` 或 `ReplaceExploredTile` 提交已探索的平直 Minecraft 三角形，空输入代表已确认的虚空。活区块通过共享纹理取得覆盖优先权，材质逐顶点计算接缝距离。远景瓦片只参与光栅，关闭碰撞、阴影、Lumen 场景、距离场、光追和 WPO 速度输出。

可运行 `python ue-renderer/Scripts/validate_end_shell.py --client-jar <本地客户端 JAR>` 检查全景和活区块交界。脚本通过正常桥接入口发送区块和相机数据，将截图、日志和对照分析写入 `Saved/EndShellValidation`。
