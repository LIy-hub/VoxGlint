# VoxGlint 岩浆材质

## 运行路径

Fabric 只在协商过流向能力的岩浆面上复用顶点颜色。每个编译区段按世界坐标缓存共享角点，取相邻岩浆单元的原版流速均值、瀑布落差和落点权重。UE 端跳过这四个通道的 sRGB 转换。旧客户端仍可使用世界空间对流。协议见 [控制映射](../protocol/README.md#会话共享内存)。

[McLava.ush](../ue-renderer/Shaders/Private/McLava.ush) 以世界坐标的斜投影连接顶面与立面。坡面通过两组错相坐标沿角点速度回溯，静止池保留大尺度对流和差速扭曲。垂直面单独按下落时间采样，在最初三格内加速，然后以恒定速度拉伸下落。在落点附近提高翻涌和开裂概率。材质不移动碰撞面或方块轮廓。

| T_McLavaField 通道 | 用途 |
| --- | --- |
| R | 扭曲后的浮壳厚度 |
| G | 碎裂和细裂隙 |
| B | 岩面微高度 |
| A | 平滑的热对流场 |

高温裂隙、冷却边缘和岩壳共享同一温度与厚度计算。色度取自维恩近似并做艺术调整，温度标尺用于配色。近处用高度的屏幕导数重建法线。静止池的浮壳还有一层随视角变化的视差，在 5 到 12 格间逐渐关闭。远处根据像素覆盖范围逐渐省略细节采样和气泡。主表面使用 Unlit，在材质内计算粗糙度、菲涅耳和一阶天空球谐响应。岩壳没有完整的延迟光照和局部镜面反射。原版图集与资源包仍提供少量颜色和发光调制。下界热浪继续使用 McNetherPost，游戏原有的火星粒子仍然保留。

## 岩浆喷发

[BridgeLavaLighting.cpp](../ue-renderer/Source/MinecraftUEViewer/Private/BridgeLavaLighting.cpp) 在地形更新时寻找连续 3 × 3 格、近似水平的熔岩表面。视点附近最多选取两个相距至少 11 格的喷口，优先保留视野内已经活动的喷口。使用现有照明遮挡数据估算净空，低顶棚会限制高度。距离超过 28 格逐渐淡出，42 格以外停止。喷发不修改存档、碰撞或游戏伤害。

喷发由世界坐标和游戏时间决定，暂停或重建区段不会改变同一次喷发。每次按事件序号生成方位角、倾角、起始延迟、强度、持续时间与第二股喷流的偏转量。方位角使用黄金角步进加独立随机偏移，相邻喷发的主轴至少相差约 35°。名义周期约 7.5 到 10 秒，起始延迟还会额外变化 0 到 1.32 秒。主喷流相对于竖直方向倾斜约 10° 到 23°，熔滴离开喷口后保留发射时的速度。

[McLavaFountain.ush](../ue-renderer/Shaders/Private/McLavaFountain.ush) 通过 GPU 顶点位移驱动封闭的鼓包、208 个大熔团和 2640 个细滴。每个喷口共 25666 个顶点。网格写入深度，熔团互相遮挡，运动矢量使用上一帧的喷发参数。每股熔浆沿速度方向拉伸，在高处收缩、冷却。回落时仅近似液面碰撞与一次低能量反弹，不检测逐滴地形碰撞。水平方块的轮廓和碰撞仍由 Minecraft 决定。

喷口热量驱动液面浮壳开裂，暖光沿着主喷流偏移。每个喷口只用一盏无阴影灯，岩壁背面可能漏光。打开 `mcue.Lava.DebugStats 1` 可以从 `LavaBurst` 日志核对喷口、事件序号、方位角、倾角和持续时间。方位角沿 UE 水平轴计算，0° 指向 Minecraft 南方，90° 指向西方。

## 调试

| 控制台变量 | 默认值 | 作用 |
| --- | ---: | --- |
| mcue.Lava.Eruptions | 2 | 同时活动的喷口上限。设为 0 会关闭喷发、局部升温和喷口灯光 |
| mcue.Lava.EruptionLight | 1 | 喷口灯光倍率，范围 0 到 5。设为 0 可以单独观察熔滴和液面 |
| mcue.Lava.VisibleRadiance | 1 | 直接观看时的亮度，带有限幅的曝光补偿 |
| mcue.Lava.ReflectionRadiance | 1 | 光追命中着色器和反射捕获。屏幕空间追踪仍读取相机画面 |
| mcue.Lava.GI | 1 | Lumen 发光卡片的能量 |
| mcue.Lava.CardRefresh | 2 | 每 0.1 秒最多主动更新的近处卡片数。0 关闭主动更新 |
| mcue.Lava.Direct | 1 | 现有聚类代理灯的强度 |
| mcue.Lava.DebugStats | 0 | 输出面、聚类和卡片数 |

卡片只读取可见材质的大尺度热对流，沿用原有覆盖率和面积归一化。主动刷新半径为 24 格，每次最多检查 32 张卡片。精细裂缝由可见材质保留，以减少 Lumen 低分辨率缓存的闪烁。可用 `r.BloomQuality 0` 单独评估发光层次。

## 重新生成

正常运行直接使用 Content/Bridge 下的四个资产。修改纹理分布时，在安装 NumPy 和 SciPy 的 Python 环境里从仓库根目录执行 `python3 ue-renderer/Scripts/bake_lava.py`，再给下面的材质生成命令增加环境变量 `MCUE_IMPORT_LAVA=1`。只改材质图时无需重新烘焙。

```bash
cd ue-renderer
MCUE_LAVA_ONLY=1 "$UE_EDITOR" "$PWD/MinecraftUEViewer.uproject" \
  -unattended -nosplash -nosound -nop4 -NullRHI -NoLiveCoding -NoEnginePlugins \
  -run=pythonscript -EnablePlugins=PythonScriptPlugin,EditorScriptingUtilities,ProceduralMeshComponent,Niagara,MinecraftAnvil,MinecraftVoxelClipmap \
  "-script=$PWD/Scripts/create_mc_materials.py"
```

UE_EDITOR 指向 UnrealEditor 可执行文件。NullRHI 仅验证资产生成。修改着色器后需在目标 RHI 运行游戏，检查材质编译日志和实机画面。Fabric 回归测试可在 fabric-bridge 目录执行 `./gradlew verifyProtocolParity verifySectionLighting verifyTerrainAtlas`。
