# 体积云、天空和局地雾

内置天气默认采用 1∶1 的主云、独立卷云和可以穿越的局部低云。每格一米，海平面 Y=63。主云底约 Y=1663，卷云中心 Y=9063。普通飞行高度仍能遇到山雾和碎云。「天空与天气」中的「局部低云」开关跨画质档保留。1∶8 压缩版只用于开发回归，菜单不提供比例选择。内置系统只控制客户端表现，Minecraft 继续决定时间、维度、雨雪列、积雪、雷击与实体运动。

所有画质档的体积云都使用 UE Mode 3，按场景渲染分辨率追踪。旧配置的 cloudRenderMode 不再生效。采样比例为零仍会关闭体积云。「天空与天气」中的「恢复预设云采样」恢复自动预算，保留云层数、云影和局部低云偏好。自适应只调整采样预算，不切换渲染模式。手动指定采样比例时预算固定。

均衡、高、纯光栅高、极高以及 Mac 上的电影档和手选 Performance 支持自动预算。Mac 电影档默认按 85% 渲染，TSR 历史为 100%，保留三层体积云和云影。独立 RHI 线程与同步栅栏可用时允许渲染提交与下一帧重叠，否则回退完整同步。Mode 3 不走依赖延后合雾的异步云路径。下文涉及 Mode 0 和 Mode 1 的图表与命令均为旧版本记录，不能用于估计当前帧率。

保留已有的手动设置、只在当前进程体验自动预算，可运行 `bash Start-Bridge-Mac.sh -VoxCloudAdaptive=preview`。这条命令不改玩家文件，也不会重新打开已关闭的体积云。命令行与开发控制台覆盖在退出后失效。

## 直接试画面

在已经编译 MinecraftUEViewerEditor 的 Mac 源码环境，从仓库根目录运行。默认引擎在 `~/Downloads/UnrealEngine-5.8.4-release`，也可以把 `UE_ROOT` 指向含 Engine 的目录。

```bash
python3 -B ue-renderer/Scripts/preview_regional_weather.py --tier RasterHigh --adaptive 1 --scale-mode 1 --local 0 --pitch -8 -24 -48 -84 --profile-gpu
python3 -B ue-renderer/Scripts/preview_regional_weather.py --tier RasterHigh --scale-mode 1 --valley --eye -80 209 -98 --yaw -46 --pitch 8 --frames 16 --freeze-time
python3 -B ue-renderer/Scripts/preview_regional_weather.py --cloud ci --pitch -20 -47 --tier High
python3 -B ue-renderer/Scripts/preview_regional_weather.py --cloud auto --weather storm --seed 42 --tier High
python3 -B ue-renderer/Scripts/preview_regional_weather.py --cloud cb --weather clear --tier High
python3 -B ue-renderer/Scripts/preview_regional_weather.py --cloud auto --tier Balanced --layers 2 --coverage 0 --mid 1
```

每次启动创建独立目录，输出 `ue.log`、生效设置、启动命令、相机轨迹和 `clean/frame_*.png`。脚本会检查云材质实际路径、档位、图层组合、PNG 完整性与尺寸。湖景由 v30 回放构建，包含 278 个区段和 196 张降水网格。它不读玩家存档。冷缓存时，两种体积云材质的 Metal 编译可能超过十分钟。预览从启动到采集的默认时限为 1,800 秒，命令行可用 `--timeout 2700` 延长。实机天气回放会为首轮编译和连接预留 1,800 秒。用 `--dry-run` 检查输入与 v30 场景编码，`--window` 显示渲染窗口，`--frames 6` 连拍，`--clock 120` 锁定起始天气秒数。

实机启动示例（PowerShell 参数使用空格）

```bash
bash Start-Bridge-Mac.sh -VoxLocalClouds=0
bash Start-Bridge-Mac.sh -VoxLocalClouds=1 -VoxCloudValley=1
bash Start-Bridge-Mac.sh -VoxCloud=ci -VoxWeather=clear -VoxCloudSeed=42
```

```powershell
.\Start-Bridge.ps1 -VoxCloudAdaptive preview -VoxLocalClouds 1 -VoxCloudValley 1
.\Start-Bridge.ps1 -VoxCloud cb -VoxWeather storm -VoxCloudSeed 42 -BridgeQuality High
```

直接启动 UE 时使用 `-VoxCloud=cb -VoxWeather=storm -VoxCloudSeed=42`。开发控制台可在同一个进程内逐条输入以下命令。无参数时显示当前值。恢复实况需要同时恢复云型和天气，可选的种子单独恢复。

```text
mcue.Weather.Select
mcue.Clouds.ScaleMode 1
mcue.Clouds.Local 1
mcue.Clouds.Valley 1
mcue.Weather.Select cloud ci
mcue.Weather.Select seed 42
mcue.Weather.Select cloud cb
mcue.Weather.Select weather storm
mcue.Weather.Select cloud auto
mcue.Weather.Select weather live
mcue.Weather.Select seed 0
mcue.Weather.Select cyclone auto
mcue.Clouds.Valley 0
```

旧尺度仅在回归测试中使用，可在回放时传 `--scale-mode 0`、实机启动时传 `-VoxCloudScaleMode=0`，或在开发控制台输入 `mcue.Clouds.ScaleMode 0`。输入 `mcue.Clouds.ScaleMode 1` 恢复。旧尺度保留七云型，关闭额外低云，和 `legacy` 材质对照独立。

## 云型和尺度

| cloud 参数 | 造型高度 km | 默认 1∶1 Y | 压缩对照 Y | 隔离观察 |
| --- | --- | --- | --- | --- |
| humilis · 淡积云 | 1.70–2.60 | 1763–2663 | 204.5–317 | 平底，小云团间留蓝天 |
| congestus · 浓积云 | 1.65–3.90 | 1713–3963 | 198.25–479.5 | 晴天也能垂直发展，主峰与副峰错开 |
| sc · 层积云 | 1.60–2.50 | 1663–2563 | 192–304.5 | 横向滚动合并，云底有孔隙 |
| ac · 高积云 | 3.20–3.95 | 3263–4013 | 392–485.75 | 独立湿带、成组小片，强上升核附近衰减 |
| ns · 雨层云 | 1.60–3.80 | 1663–3863 | 192–467 | 连片湿区靠光学厚度产生明暗 |
| cb · 积雨云 | 1.60–7.90 | 1663–7963 | 192–979.5 | 连续主塔、侧峰和砧顶 |
| ci · 卷云 | 9.00 独立球壳 | 9063 | 8840 | 关掉前景体积云和平面，单看冰晶尾丝 |
| auto | 按天气混合 | 随云型 | 随云型 | 正常游戏路径 |
| clear | 关云 | 无 | 无 | 保留散射、日月和地形 |
| legacy | 旧材质 | 原高度 | 原高度 | 对照旧的晴雨切换材质，天空仍使用新版卷云 |

`weather` 支持 `live / clear / rain / storm`。单独看云的命令不改天气。实机 `live` 使用 MC 输入。合成湖景的 `live` 默认给 ns 喂雨、cb 喂雷雨，其他模式晴天。想排除雨丝影响，用 `--weather clear`。天气测试覆盖只在允许天气的主世界生效，降水列仍决定各处雨雪与遮蔽。它不会向服务器发指令，也不会编造雷击包。暂停时演化时钟和气候插值保持冻结。

`seed` 接受 0–65535 整数。画质切换保留相位和种子。调浓度使用现有 `mcue.Clouds.Coverage`、`mcue.Clouds.MidLayer`、`mcue.Clouds.Cirrus`，回放脚本对应 `--coverage 0..1`、`--mid 0..2`、`--cirrus 0..4`。单云型观察固定低中云的输入浓度，避免被当前天气抹去，卷云仍受自身浓度控制。

### 坐标和包络

MC 的 X 向东、Z 向南、Y 向上，传到 UE 为 `100 (Z, −X, Y)` 厘米。根节点平移和大气切平面偏移分开处理，光照采样用实际 UE 位置。1 格等于 1 米，大气参考面在 Y=−160，海平面在 Y=63。设 z 为造型空间海拔 km，s 为三个轴共同使用的尺度。常规体积云使用

```text
1∶1    s = 1      Y = 63 + 1000 z            BottomKm = 1.823
压缩版  s = 1/8    Y = 192 + 125 (z − 1.60)    BottomKm = 0.352
h = (Y + 160) / 1000                           [km]
z = 1.60 + (h − BottomKm) / s
σt = 0.07 ρ / s                                [m⁻¹]
τ = ∫ σt ds                                    T = exp(−τ)
```

在相同的造型光程上，缩短距离同时增加消光，保持柱光学厚度。1∶1 去掉旧的八倍消光。真实尺度下太阳、大气透视、云影和距离雾都使用同一个高度基准。压缩版保留原来的独立高空球壳。地球半径、玩家坐标和地形不参与缩放。

`FGeometry` 给主壳、光照和材质提供统一变换。压缩版普通云壳厚 0.7875 km。1∶1 晴天三层的主壳厚 2.35 km，允许深对流时增至 6.30 km。上界使用整个天气场允许的峰值，扩张当帧生效，普通天气收缩有 3 秒保留和 0.65 km/s 的回落速度。眼前没有雨时，远处仍能看到塔顶。大气散射与日照使用另外计算的有效云顶。真实尺度的轨道加速延后到 Y=48000 之后，`--survey` 可关闭轨道加速，便于用高空相机测气旋。

## 帧内架构

1. `BridgeRegionalWeather` 解析 MC 输入、维度、命令行、天气种子、画质和测试覆盖。按周期积分的风程与世界种子决定区域构图。相机只决定可见度和采样精度。
2. `BridgeEnvironment` 确定云层包络、局地体积和天气变化。由 `FBridgeAtmosphereBus` 共享光向、风、湿度代理、地面列、云顶和时钟。世界重定位时主云的 XY 风程抵消根节点位移。
3. `BridgeEnvironmentMaterials::WriteRegionalCloud` 写入天气、造型、风程、LOD、采样、几何与光照向量。普通主云使用原生 `UVolumetricCloudComponent`。全光照材质为 `M_CloudStudy`，实时阴影复用为 `M_CloudShadowMap`。两者引用同一个 `McRegionalCloud.ush`。保守密度 X 标出占用，YZ 缓存消光和天空可见度，W=−1 表示可重用。只在所有贡献都为零时剔除。
4. `M_CirrusSky` 只求一次冰晶球壳交点。主云由 UE 透射合成，`M_LocalCloud` 注入原生体积雾。局部碎云不延长主云射线，也不通过全屏叠加给前景重复消光。天空路径、雾路径和主云的分界仍受 UE 原生合成限制，详见文末。
5. 显式单云型观察临时使用内置云。Stock、Fixture、UDS/UDW、其他维度和空间淡出仍保留。比较前应关掉额外的 Fixture 与 PreviewNative 调试覆盖。缺少新版材质时输出告警并回退。

## 生成与光学

游戏时钟、风程、云、雾和局地气旋使用同一时基。内部用双精度累加经过的秒数，传给材质时才取浮点秒数。普通慢帧可累计至 1 s，粒子与气候插值仍按最多 0.1 s 更新。保留暂停恢复、录制时钟覆盖与 MC 大幅跳时重同步。天气循环每 86,400 秒重复，录像测试可在 86,399.5 秒开始连拍 25 帧，检查过零点时的连续性。

`N` 表示 64³ 晶格的三次权重插值，`ss` 表示 smoothstep。累计风程 W 以造型 km 表示，d 为日内相位。默认 W=(768,256)d，256 km 的周期在日界闭合。位移在 1∶1 下约为每模拟秒 9.37 m，在压缩版约为 1.17 m。默认尺度可用 `--wind-mps` 选取日界瞬时风速。每轴的请求日程 A 调整到整周期 B=256 round(A/256)，`W = Bd + (A−B) sin(2πd)/(2π)`。这会使非整周期的风速在日内变化。小风速下个别分量会反向，属于周期轨迹近似。

```text
P = mod(worldXY / s + seedOffset − W, 256) − (0.112,0.032) (z − 1.6) (1 + 0.72 storm)
C = 0.58 moisture + 0.42 belt
S = saturate(0.77 belt + 0.23 moisture + 0.18 wet)
storm = max(thunder, 0.62 ss(0.36,0.98,rain))
ρ = max(ρhumilis, ρcongestus, ρsc, ρac, ρns, ρcb)
```

U 取独立的三维热泡噪声。积雨云用造型空间 8 km（压缩版 1 km）抖动网格的四个邻近单体，每个单体有独立的生长相位，主核收腰后向下风向偏移，两侧副峰错开消退。砧部展开晚于主塔，只在成熟的深对流上部横向展开。六种密度取最大值以限制同一团水汽的重复消光。0.07 为继承原材质的消光标度，外层距离衰减和光照交给 UE。云团位置只用世界坐标、种子和模拟时间计算。视距和像素足迹用于衰减高频。

单体的抖动随机数为 r=(x,y,w)。令 ss(a,b,u) 为 smoothstep，b₁ 和 b₂ 为均值约零、取值在 [−0.5,0.5] 内的云瓣噪声。柱顶按主核 core 与外流 cap 两者的强度降低周缘。多个单体相交时取各通道的最大值。

```text
age = frac(t / 1200 + w + 0.42 (x−y))
up = ss(0.04,0.38,age) [1−ss(0.66,0.96,age)]
spread = ss(0.38,0.60,age) [1−ss(0.65,0.89,age)] ss(0.46,0.86,x)
ceiling = 4.60 + 2.90 x + 0.29 y − 1.55 (1−up) − 0.86 [1−max(core,0.76 cap)]
cellTop = ceiling × ss(0,0.27,max(core,cap))
peak = clamp(maxCells(cellTop) − 1.45 (1−storm) + 0.38 b₁ + 0.16 b₂, 2.15, 7.82)
```

峰值上限比 7.90 km 壳顶低 80 m。3.95 km 以上，单体强度为零或高度超过所有单体连同表面噪声能达到的高度时可直接退出。此处用 0.271 km 作为噪声上界，保留 1 m 计算余量。

卷云用球面交点计算冰晶坐标，在高空风向坐标里按 14×8 的网格抖动布置云头。尾迹参数 t=clamp(−x/L,0,1)，曲率由下式给出。高频按导数覆盖的足迹衰减。低成本反射捕获仍保留相同的湿区、源头和流向。日落大气透视、夜间 SH 与 22° 月晕沿用原路径。

```text
bend(t) = hook [sqrt(t+0.016) − sqrt(0.016) − 0.78 t²] + tilt t
width(t) = (0.52 + 0.87 r) (0.81 + 2.05 t)
τice = 140 × 0.00175 × density^1.28 / (1 + 0.45 density^1.28) × pathScale × amount
αice = (1 − exp(−τice)) × horizonFade
Lout = (1 − αice) Lsky + αice (Lair + Tair Lice)
```

云头和尾丝由同一局部源产生，卷钩的参照形态见 [WMO 钩状云图例](https://cloudatlas.wmo.int/en/clouds-species-uncinus.html)。造型参考冰晶下落时受到风切变影响的现象。[世界气象组织《国际云图集》](https://cloudatlas.wmo.int/en/physical-constitution-cirrus.html) 上述曲率、寿命与消光系数为实时渲染控制量。当前没有求解三维流体方程或逐云追踪降水粒子。

### 构图与云量

从 160 组同机位密度预览挑选出三组参考，机位为 MC (34,68.9,−6)，偏航 84°，仰角 22°，时钟 120 秒。用 `--seed 11` 留出更多晴空，`--seed 63` 强调一侧主峰，`--seed 87` 增加错层云团。默认种子 0 的体积部分采用 63，卷云仍用自己的 0 号相位。可在控制台用 `mcue.Weather.Select seed 11` 快速预览通透版本，`mcue.Weather.Select seed 0` 恢复默认。单独查看某类云时不施加混合模式的云量修正。环境变化由世界坐标和风程驱动，不随镜头旋转或玩家位置重抽种子。随着阴天增强，晴天偏置平滑退出。

| 基准 | 晴天覆盖输入 0.5 时 | 中云倍率 | 卷云倍率 |
| --- | ---: | ---: | ---: |
| 11 | 0.475 | 0.78 | 0.82 |
| 0 或 63 | 0.482 | 0.80 | 0.68 |
| 87 | 0.488 | 0.88 | 0.54 |

覆盖控制保留零和满量端点。对输入 c 和表中相对 0.5 的差值 b，晴天使用 `c + 4bc(1−c)`。该参数是密度阈值控制量，屏幕占比取决于当时所在位置和方向。

以晴天、时钟 120 s、三层高档、覆盖输入 0.50 为例，Metal 用 16,384 条等立体角射线采样主云，从仰角 11.54° 到天顶，统计平均 `1−T`。1∶1 下 0、11、87 三个种子分别约为 28.3%、31.3%、39.9%，压缩版约为 25.5%、27.1%、32.7%。这个统计量不包含地形和卷云。单个机位上最通透的种子，在整片天空的平均值上未必最小。保留 0.50，避免在原来压缩版上额外增厚。

### 臭氧和雾

`mcue.Atmosphere.Ozone 1` 在现有 SkyAtmosphere 的 OtherAbsorption 上使用 UE 5.8.4 的系数。每个位置只积分一次，气溶胶继续使用 Mie 路径。数值取自该引擎的 `SkyAtmosphereComponent.cpp` 和 `BridgeEnvironment::ApplyOzone`，可用 `--ozone 0` 对照原风格。

```text
n(h) = max(0, 1 − |h − 25.223| / 15)
σO₃(h) = n(h) × (0.000650, 0.001881, 0.000085) km⁻¹
```

没有给台风添加第二层臭氧，也不随雨量调节臭氧系数。太阳入射、大气透视和天空多次散射沿用 UE 的光学积分。[Hillaire 的实时大气渲染方法](https://diglib.eg.org/items/8a3e5350-18b3-46bd-9274-3add5af88c75)

低空保持高度雾，局部水滴只在 1∶1 下的内置混合云和原生体积雾可用时启用。每 0.5 秒或跨格时刷新 9×9 个间距 160 m 的候选格，每格读取中心和四邻的 MC 地表。未知列衰减地形贡献。坡向、近水、积雪、雨后残留和晨昏冷却全部是视觉代理。时钟、降水和风向来自同一个环境帧。

```text
M = 0.35 湿度 + 0.20 雨后残留 + 0.15 晨昏冷却 + 0.15 迎风抬升 + 0.15 近水
G = ss(0.48, 0.75, M + 0.18 (2 Ncell − 1))
A = G (0.62 + 0.38 sin φ) (1 − ss(390, 545, 距离m)) × 露天因子
```

每格有独立形态、寿命相位与海拔。已知地形上的中心离平滑地表约 90–192、170–370 或 360–670 m，半厚 35–77 m。超出可见距离的高层碎云可在飞近时看到。固定样例使用半厚 68 m、长半轴 139 m 和固定种子。用 `--scale-mode 1 --valley-at -635 211 6` 可移动测试中心，或在控制台设置 `mcue.Clouds.ValleyX/Y/Z` 对应的三个整数。测试不改变自然生成规则。

局部材质的包围盒关闭碰撞、投影、距离场、导航和光追可见性，只做体积雾注入。空区释放体积，雾网格不因低云而启用。存在局地水滴时体积雾最远为 510 m，主云视程保持独立。灰度消光、云内天光补偿和直接照明分开处理，暗处和空体素没有额外发光。水面、实体和地形的深度遮挡沿用 UE。雾网格限制了近距离能解析的最小轮廓。


## 区域事件与气旋

普通雷雨继续使用连续主塔和雨层云。台风需要独立事件。为便于研发检查，下面的命令绕过抽签和海面检查，在测试时钟 120 秒、MC (0, 0) 附近放置成熟期风暴。它只覆盖客户端渲染。合成湖景之外的蓝色区域是天空背景，真实地图取决于已加载区块。

```bash
python3 -B ue-renderer/Scripts/preview_regional_weather.py --tier RasterHigh --scale-mode 1 --weather storm --cyclone mature --survey --eye 0 100 0 --flight 100 3000 11000 --yaw 73 --pitch -14 --sun 1.08 --profile-gpu
python3 -B ue-renderer/Scripts/preview_regional_weather.py --tier RasterHigh --scale-mode 1 --weather storm --cyclone mature --survey --eye 0 115000 0 --flight 115000 192000 --yaw 73 --pitch 89 --sun 1.08 --profile-gpu
bash Start-Bridge-Mac.sh -VoxCloudScaleMode=1 -VoxCyclone=mature -VoxWeather=storm
```

`--cyclone`、`-VoxCyclone` 和 `mcue.Weather.Select cyclone` 都接受 auto / off / depression / typhoon / mature / decay。控制台也可以把 `mcue.Weather.Cyclone` 设为 −1 至 4。北半球取正纬度，南半球测试用 `--cyclone-latitude -18`。测试阶段固定强度，时钟继续驱动涡旋和湿区。降雨与雷暴仍由天气输入授权，`--weather clear` 的强制风暴只显示云和风。

### 自然触发

- `BridgeCyclone::Candidate` 根据世界种子、测试种子、世界格坐标和模拟时隙确定中心、移速、旋向和生命周期。造型空间 640 km 一格，每 1,800 模拟秒只有一次确定性机会。使用 MC 输入的 86,400 秒循环时钟，世界种子缺失时用 0。暂停、转头、在同一格重进都不会重新抽签。压缩版对平面位置和半径使用同一缩放。
- 需要主世界允许天气、内置体积云自动混合、全局降水大于 0.66 且雷暴强度大于 0.52。默认 `mcue.Weather.CycloneChance=0.003` 是初始抽签概率。另有湿度代理 ≥0.72、垂直切变代理 ≤12 m/s、风暴距离和海面证据门槛。实际遇见概率更低。把 `--cyclone-chance` 调到 1 仍要通过这些检查。
- 只在抽中后查 5×5 地表列，间距 28 格。至少 16 列已知，其中至少三分之二是海平面附近且支持雨的水面。海面样本来自当前可用的 MC 区块，属于准入代理，无法据此断言远端风暴中心有暖海水。区块数据不足时延后检查，中心和抽签结果不变。没有活动事件时不申请气旋纹理或派发积分任务。
- 自然强度 `a = ss(0,390,t) [1−ss(840,1200,t)]`。前 180 秒为低压阶段，然后逐渐发展，390–840 秒为成熟期，1,200 秒消散，随后 600 秒冷却。MC 撤销天气许可时退出。位置由纪元、中心和移速计算，只有一个事件能影响同一位置。当前无海温数据、完整登陆预测或服务器端气压模拟。

### 风压与水量

取局部东、北、上，MC 的 Z 向南。成熟样例的环境气压为 101,000 Pa，中心气压为 `101000 − 7200 a²` Pa，最大风速附近的特征半径 Rm 为 32 km，B=1.48，ρ=1.15 kg/m³。眼墙与眼口分别控制，眼墙随高度向外倾斜，弱低压没有清晰的眼。参数化径向基线采用 [Holland (1980)](https://journals.ametsoc.org/view/journals/mwre/108/8/1520-0493_1980_108_1212_aamotw_2_0_co_2.xml)，眼、眼墙和外围雨带形态参考 [NOAA 的热带气旋结构说明](https://www.noaa.gov/jetstream/tropical/tropical-cyclone-introduction/tropical-cyclone-structure) 与 [NASA 的 Vamco 卫星观测](https://science.nasa.gov/earth/earth-observatory/typhoon-vamco-39868/)。

```text
x = (Rm/r)^B                       Δp = penv − pc
p = pc + Δp exp(−x)                 f = 2 Ω sin φ
Vg = sqrt(B Δp x exp(−x)/ρ + (|f|r/2)²) − |f|r/2
r = 0 或 x > 700 时取 p = pc，Vg = 0
f = 0 时 Vmax² = B Δp/(ρ e)
```

`Flow` 将梯度风投到切向，近地折减至 78%，到 950 m 后恢复。高空减弱旋转，叠加移速、风切变和两个 4 km 有限核中尺度涡旋。水平合速度限制 92 m/s，194–275 km 之间淡回环境风。次级环流使用轴对称流函数，中心的 ψ 为 O(r²)。这项控制近地辐合、眼墙抬升、眼内下沉、高空出流，不保证添加切变和涡旋后的全部风场无散度。

```text
H = 16500 m，u = 12 a m/s，s = r / Rm
g = s exp(1−s) [ss(0.56,1.33,s) − 0.074 exp(−2s²)]
ψ/ρ = H u r g sin(πz/H) / π
ur = −∂zψ/(ρr)                      w = ∂rψ/(ρr)
```

`BridgeCycloneField` 在以风暴为中心的 560 km 区域保存 256² 个柱，网格间距 2,187.5 m。具有不同螺距的雨带叠加局部湿度扰动形成初始条件。液态水和冰相分别用 1.8 km、13.6 km 的速度，以中点 RK2 半拉格朗日回溯。下式中 v 已扣除参考平移量，q 为水汽、液态水、冰或降水代理。

```text
xm = x − Δt v(x) / 2
qadv(x) = bilinear(q, x − Δt v(xm))       Δt = 20 s
qsat = 0.63 − 0.30 lift
condense = 0.23 max(qv−qsat, 0)
evaporate = min(ql, 0.16 max(qsat−qv, 0))
freeze = 0.063 lift ql                   melt = (0.085−0.06 lift) qi
rainout = 0.112 max(ql−0.125, 0)         fallout = 0.13 qr
```

交换逐项从源相扣除，补水与降出单独记录。半拉格朗日插值会改变全域水量，交换残差与输运漂移分开检查。每个时间节点按固定窗口重算最多 24 步，强制样例使用 16 步，保证回放和晚加入一致。工作线程只读普通值，游戏线程只取完成结果。每个节点提前 2 秒请求下一段，复用上一段的终点。另一个线程池任务对同一个不可变场插值并打包，每半个模拟秒至多上传一次 RGBA8。渲染命令持有上传区间的共享引用直到拷贝结束，切换世界直接丢弃过时任务的结果。四通道分别是消光代理、冰、降水和归一化云顶。CPU 降水从未量化的相同两帧场双线性读取。

眼墙内核之外，115–275 km 的过渡使用同一组随风暴平移的非轴对称扰动，`Influence` 和材质共用边界。局部云按每个湿区格的世界位置取风和雨，避免将眼内静风套到眼墙。

风暴期间仅该区域放宽主壳至造型海拔 17.8 km，追踪上限 330 km。高度有上限的连续塔身、外倾眼墙、砧部冰相和眼内低云残留共用一次体积积分。普通 9 km 卷云壳受出流调制。近地风、降水权重、雾、地表湿润、植被和水面共用环境帧。降水只衰减已有的 MC 雨雪。强制测试不改变游戏物理。该模型用于实时视觉模拟，水量为无量纲代理，不能用作气象预报。

## 抗闪、LOD 和帧预算

画面中看见更多天空时，参与体积积分的像素会增加。一条视线的开销近似等于沿视线的密度评估，再加上已占用位置朝光源的二次积分。纹理读取只是密度评估的一部分。可分别关卷云、切换主云光照、固定采样、关闭所有云，并保持地形和相机不变，区分这些开销。

### 近云采样（旧版重建路径记录）

以下是旧版实验条件。当前使用 Mode 3，设置入口和预算规则见本文开头。

旧版实时自适应保持 UE Volumetric Render Target Mode 0。原生路径先从四分之一线性分辨率追踪，利用历史重建到半分辨率，再双边上采样。全程保留场景深度，主云只经过一次时域重建。相机切换、传送、尺度变化、通过调试命令替换云型或种子时，清除不兼容的历史。调整采样上限、风速或移动细节阈值时保留历史。手动选项 0 / 1 / 2 分别使用引擎的 Mode 0 / 1 / 3。

设 L 为视线在当前壳层内、最大追踪距离和场景深度共同限定的长度，D 为样本数达到上限所需的光程。UE 5.8.4 的 `VolumetricCloud.usf` 用下式确定步距，先确定步距再约束循环上限。

```text
N = floor(max(Nmin, Nmax saturate(L / D)))
Δs = L / N
```

材质可见的输入是视线、投影导数、眼高和壳层参数。近场用局部平面近似球壳上下交点来估计 L，截到本次追踪距离。材质估计无法直接拿到原生循环每个像素的深度截断，靠近遮挡物时以原生深度测试为准。主视线的世界空间足迹和频率以造型 km 计算。

```text
w = nearFilter × proximity × [1−ss(1.04,3.84,d/s)]
a = max(投影像素宽度 / s, 0.48 Δs w / s)
band(f) = 1−ss(0.30,1.55,a f)
```

保留分层蓝噪声。近距离长步距时将密度取样点部分拉向当前分层的中点，偏移在分层边界平滑归零，避免跨格跳变。云头、毛边和细蚀刻先按足迹和距离降权，权重归零才跳过纹理读取。保留大尺度湿区、底座、主峰与砧顶。光源射线、反射和阴影图不使用玩家的距离权重。只在保守密度为零时跳过光照，空步仍为 1，防止漏掉薄边。

主云和低云各用自己的采样路径。主云按已开启的高度区间做近场估计，在 1∶1 下，靠近云层时进入阈值依次为 384、288、192、96 m，离开时各多留 32 m 防止来回切档。压缩版的四个距离与迟滞均为上述值的 1/4。近场判断包含独立的降水高度区间。即使晴天积云量设为零，雨层云仍会消光。初生高塔使用主核和表面噪声能达到的高度上界。天光的平滑云顶和风暴散去后尚未缩回的空壳均不参与近场判断。高度区间是保守估计，不能逐点证明有水滴。

实时档在云层外侧 480 m 开始把 50 km 视程平滑收到 14 km，0.75 km 内的微调不更新追踪范围。近场保留更高的视线步数和最低步数。手动 Mode 0 和 Mode 1 的 1∶1 实时档也应用上述近场视程。手动全分辨率和固定采样电影档保留 50 km。压缩回归按比例转换。局部低云只占用体积雾格，不把玩家从地面到雷暴云顶都当成主云近场。

普通积雨云可延伸至 7.9 km。若只看高度，漫长的塔间飞行也会被当成穿云。实际尺度下，`TowerGapKm` 在 CPU 端查询最近的 3×3 个单体。种子、水平风程、主轴倾斜、年龄、顶部、两侧副峰和上部外流与 `McRegionalTower` 使用相同的坐标和曲线。按椭圆半径 rx、ry 和相对主轴的偏移 u、v 估计边缘距离。以下均以 km 计。

```text
d = min(rx,ry) × (sqrt((u/rx)²+(v/ry)²) − 1) − 0.86
Dcell = max(min(dcore, dleft, dright, dshelf), z − peak − 0.271, 12 (0.10 − up))
Dcb = max(1.60 − z, z − zmax, min(Dcell))
```

副峰和砧顶另用各自的高度、成熟度限制 d。0.86 km 是为湿度扰动和轮廓噪声预留的估算余量。它只影响视线采样预算、近场滤波和视程。合并时再与普通云层和雨层云的垂直距离取最小值。主壳上界、太阳遮蔽、反射和云体密度不依赖这次估算。台风有自己的厚壳路径，压缩对照沿用高度判断。

| 实时画质 | 视线采样上限，远 → 近 | 阴影射线上限 | D，远 → 近 (km) | 云影 / 天空 AO 纹理上限 |
| --- | --- | --- | --- | --- |
| Balanced | 56 / 62 / 88 → 96 / 128 / 160 | 4 / 5 / 6 | 3.2 / 3.5 / 4.2 → 2.6 / 2.9 / 3.3 | 320 / 160 |
| High、RasterHigh | 96 / 128 / 192 → 144 / 176 / 224 | 6 / 8 / 12 | 4.8 / 5.6 / 6.4 → 3.4 / 3.8 / 4.4 | 384 / 192 |
| Ultra | 128 / 192 / 256 → 176 / 224 / 288 | 8 / 12 / 16 | 5.6 / 6.4 / 7.6 → 3.8 / 4.4 / 4.8 | 448 / 224 |

每组三个值按负载高、常规、有余量排列。采样和纹理均为上限。阴影图复用时，常规主云不再为每一步逐点追踪太阳遮蔽。云影和天空 AO 是否启用仍取决于用户开关和画质。稀有深对流事件的壳厚达 16.2 km，需要独立步距和光照。其 D 从远处的 22.4 km 缩短至近处 9.6 km，纯光栅高档阴影上限改为 3 / 5 / 8。普通雷雨不走这个分支。

Mac 实时画质档在 1∶1 下手动选择全分辨率时，默认也复用云影。VRT 仍为 Mode 3，视线预算和玩家保存的采样比例保持不变。复用云影会改变部分云底明暗，阴影射线步数只是上限。固定采样电影档、关闭云影、深对流气旋和空间视图保留逐点追光路径。开发控制台用 `mcue.Clouds.LightMode 0` 强制逐点追光，用 `mcue.Clouds.LightMode -1` 恢复默认。

在 Mac 版的合成湖景回放中，清空两项手动采样，固定 640 × 360 输出和仰角 48°。均衡、高、纯光栅高、极高分别进入 Mode 0 的 56 / 4、96 / 6、96 / 6、128 / 8。均衡默认一层，其余三档三层。这次历史回放中 Mac Performance 使用了电影档的 Mode 3、512 / 32，现已调整。自动选择中的低显存回退仍沿用轻量预设。这个测试只验证路由，同一输出尺寸下不同画质的实际渲染比例、照明和阴影仍有区别。

### 控制与并行

- `BridgeCloudBudget::FController` 只消费已完成的 RHI GPU 帧时间，和移动光照控制器共享读取。整帧目标取用户的动态分辨率目标帧率，未指定时 16.67 ms。没有可靠云分项时只根据整帧压力调整，无法判定超时一定由云造成。
- 每个有效样本对时间窗口最多贡献 50 ms。令 t=min(ms,50)，用 t/(120+t) 更新指数均值。均值超过目标的 106% 且本帧超时，至少 7 帧并累计 300 ms 后降一级。均值低于目标的 76% 且本帧低于 90%，至少 24 帧并累计 1,600 ms 后升一级。中间区间衰减证据，反向则清窗。大于等于 250 ms 的帧和无效数值跳过。失去有效历史、切场景、采集读回和长暂停清理积累，读回后跳过 5 个已完成的帧。
- `BridgeQuality` 统一写入云采样 CVar。自适应启用时，旧的移动光照降档不再叠加修改云。预算变化不切换 VRT 模式，不重建阴影图，不改变图层、世界尺度、场景分辨率或玩家文件。Mac 手动 Performance 保留原生分辨率和三层云，区域体积云默认使用均衡档的自适应预算，远景从 Mode 0、62 / 5 起步。手调模式或采样比例仍优先，Cinematic 保留原路径。
- CPU 侧只在活动气旋期间向线程池投递水量工作。工作线程不访问 Actor 或纹理。无事件时没有风暴积分和上传。地表列仍由游戏线程读取，局地湿区缓存与渲染提交分开。
- 原生异步需要 RHI 支持高效计算和深度模板分离，相关 UAV 格式可用，允许 RDG 异步，未开启冲突的 MSAA、调试视图或高质量大气透视，且 `r.VolumetricCloud.ApplyFogLate=1`。UE 5.8.4 的 `ShouldVolumetricCloudsApplyFogDuringUpsampling` 仅在原生 VRT Mode 0 和 2 支持延后合雾。同步检查生效模式和即将切换的模式，符合条件才请求 `r.VolumetricRenderTarget.PreferAsyncCompute=1`。不强制打开全局异步，不自行插入等待。RDG 决定实际调度和资源依赖。
- 生效文件中 `mcue.Clouds.AsyncCompute` 是功能开关，`CloudAsyncRHI` 是 RHI 的高效异步能力，`CloudAsyncRequested` 是通过资格检查后的请求。实际首选值还要看 `r.VolumetricRenderTarget.PreferAsyncCompute`。是否与不透明光照重叠需要 GPU 双队列时间线。不要把开关差值直接解释为异步收益。

### 诊断入口

| 控制台 | 合成回放 | 用途 |
| --- | --- | --- |
| mcue.Clouds.Adaptive | --adaptive 0 / 1 / 2 | 固定 / 允许自适应 / 当前进程预览。回放显式指定 1 会在副本中去掉旧的手动采样覆盖。省略时尊重提供的设置文件 |
| mcue.Clouds.TargetMs | --cloud-target-ms 41.67 | 改整帧实验目标。控制台设 0 恢复 |
| mcue.Clouds.RegionalLOD | --lod 0 / 1 / 2 | 不按距离裁剪 / 分档默认 / 更早裁剪 |
| mcue.Clouds.NearFilter | --near-filter 0..3 | 0 关闭近场滤波，1 为基准 |
| mcue.Clouds.NearRangeKm | --near-range-km 8..50 | 造型空间近场视程，控制台设 0 自动 |
| mcue.Clouds.LightMode | --cloud-light auto / trace / map | −1 自动、0 逐点追踪、1 有条件使用云影图 |
| mcue.Clouds.AsyncCompute | --cloud-async 0 / 1 | 强制图形队列或允许原生异步 |
| mcue.Clouds.MapBudget | 实机或控制台 | 1 分档固定纹理上限，0 对照手动档上限 |

在 `minecraftue-quality.txt.effective` 核对 `CloudAdaptive`、`CloudBudgetLevel`、`CloudNearBand`、`CloudTargetMs`、`CloudScaleMode`、`CloudBaseKm`、`CloudHeightKm`、`CloudTraceKm`、`CloudLocalVolumes`、`CloudCyclone`、`CloudCachedLight` 以及 UE 的最终 CVar。未启用主云时部分字段会归零。100% 采样比例只表示原始偏好，实时预算以实际步数上限为准。

## 回归与验收

### 复现

在仓库根目录执行。金属图形接口测试需要 Mac、引擎中的 ShaderConductor 和系统 Metal。C++ 策略测试只依赖标准库。连续帧分析依赖 NumPy、Pillow，启用运动补偿还需要 OpenCV。

```bash
clang++ -std=c++17 -Wall -Wextra -Werror -O2 ue-renderer/Tests/RegionalWeather.cpp -o /tmp/vg-regional && /tmp/vg-regional
clang++ -std=c++17 -Wall -Wextra -Werror -O2 ue-renderer/Tests/Cyclone.cpp -o /tmp/vg-cyclone && /tmp/vg-cyclone
clang++ -std=c++17 -O2 -Wall -Wextra -Werror -Itools/architecture/climate_test_shim -Iue-renderer/Source/MinecraftUEViewer/Private tools/architecture/bridge_climate_parity.cpp -o /tmp/vg-clock && /tmp/vg-clock
python3 -B ue-renderer/Tests/check_regional_cloud_metal.py
PYTHONPATH=tools python3 -B -m unittest tools.test_arch_regional_weather

# 同一云内位置，固定天气与相机 / 同步移动
root=$(mktemp -d)
python3 -B ue-renderer/Scripts/preview_regional_weather.py --tier RasterHigh --width 960 --eye -640 1799 -784 --yaw -46 --pitch 8 --frames 16 --freeze-time --local 0 --output "$root/hold"
python3 -B ue-renderer/Scripts/preview_regional_weather.py --tier RasterHigh --width 960 --eye -640 1919 -784 --yaw -46 --pitch 8 --frames 16 --move 2.4 2.24 3.04 --local 0 --output "$root/fly"
# 先偏航 30° 并抬头 15°，随后原地停住
python3 -B ue-renderer/Scripts/preview_regional_weather.py --tier RasterHigh --width 960 --eye -655 1799 -784 --yaw -76 --pitch 23 --turn 2 -1 --move 1 0 0 --local 0 --freeze-time --frames 16 --hold-frames 32 --output "$root/turn"
python3 -B ue-renderer/Tests/check_cloud_sequence.py --flow "$root/hold" "$root/fly" "$root/turn"

# 穿过卷云中心，每帧升高 1 m
python3 -B ue-renderer/Scripts/preview_regional_weather.py --tier RasterHigh --cloud ci --seed 90 --local 0 --clock 120 --width 768 --yaw 73 --pitch -65 0 65 --eye 0 9055 0 --move 0 1 0 --frames 17 --freeze-time --warmup 72 --output "$root/ice"
python3 -B ue-renderer/Tests/check_cloud_sequence.py --roi .125 .125 .875 .875 --trace709 "$root/ice"

# 调整目标以触发升降档。按机器实际负载选目标和帧数
python3 -B ue-renderer/Scripts/preview_regional_weather.py --tier RasterHigh --width 1280 --adaptive 1 --local 0 --cloud-target-ms 41.67 --flight 68.9 280 68.9 --pitch 8 --profile-gpu --profile-frames 460

# 以下命令需要已生成的 PrismFoundry 和 v26.2 客户端
bash tools/run_voxel_gi_metal.sh weather default RasterHigh
bash tools/run_voxel_gi_metal.sh weather default-valley RasterHigh
bash tools/run_voxel_gi_metal.sh weather physical RasterHigh
bash tools/run_voxel_gi_metal.sh weather pair-real RasterHigh
bash tools/run_voxel_gi_metal.sh weather pair-saved RasterHigh
bash tools/run_voxel_gi_metal.sh weather pair-real-fixed RasterHigh
bash tools/run_voxel_gi_metal.sh weather pair-real-ice RasterHigh
bash tools/run_voxel_gi_metal.sh weather pair-light RasterHigh
bash tools/run_voxel_gi_metal.sh weather pair-local RasterHigh
bash tools/run_voxel_gi_metal.sh weather pair-real-async RasterHigh
bash tools/run_voxel_gi_metal.sh weather pair-real-rhi RasterHigh

# 连拍与计时分开。使用脚本首行打印的独立目录替换下方路径
bash tools/run_voxel_gi_metal.sh weather flight-local RasterHigh
bash tools/run_voxel_gi_metal.sh weather flight-main RasterHigh
python3 -B ue-renderer/Tests/check_cloud_sequence.py --flow --take clean1 /path/to/run
python3 -B ue-renderer/Tests/check_cloud_sequence.py --flow --take clean2 /path/to/run
```

`check_cloud_sequence.py` 取画面横向 12%–76%、纵向 12%–71% 的区域，按 8 位亮度计算相邻帧绝对差。`--flow` 额外用双向光流检查运动补偿后的残差，并报告有效跟踪比例。冻结时钟且移动或旋转时可追加 `--hold-frames 32`。抵达终点的第一帧记作偏移 0，随后在同一机位多拍 32 帧。最后 8 帧均值只用作参考，停下前后分别统计。停下后的差异包含历史收敛、抖动与曝光影响，不能换算成输入延迟。

`default` 不覆盖尺度、低云或自适应，读取当前图形文件的副本，但固定其他场景条件，包括使用内置云和关闭动态分辨率。`default-valley` 在跟随预设时强制放置一片局地云。`pair-saved` 要求已有手动且已启用的云，测试「预览、原设置、原设置、预览」。其他成对脚本用「自动、对照、对照、自动」。`pair-real` 的对照关闭主云和卷云，`pair-real-fixed` 用固定采样，`pair-real-ice` 仅关闭卷云，`pair-light` 强制逐点阴影，`pair-local` 打开固定低云，`pair-real-async` 禁止异步。旧的 `pair`、`pair-ice`、`pair-fixed`、`pair-async` 为压缩版回归。

`pair-real-rhi` 在独立的回放配置中请求项目已有的 RHI 提交重叠模式。A 使用完全同步，B 只允许 RHI 提交与下一帧重叠。B 保留帧末渲染线程栅栏。没有独立 RHI 线程或不满足 `r.GTSyncType >= 1` 时，两侧均使用完全同步。脚本在计时帧逐帧核对 `McShot/FrameSyncMode` 为 0 或 2，拒绝普通的滞后一帧模式 1。对比 `FrameTime`、`GameThreadTime`、`RenderThreadTime`、`RHIThreadTime` 和 `GPUTime` 时，各项并行不可相加。该测试不修改普通游戏的帧同步选项。

`flight-local` 在同一存档的真实地形上，固定主云、时钟、画质和曝光范围，先关闭低云，再启用固定样例。两次都走同一条轨迹，Y=209 看云边、Y=228 俯视、连续飞入、转向后停住。每次 120 张原图。每张图对照记录里的场景区段、待处理队列、采集索引、预算和低云数量。这里不从读回图片的帧统计 GPU 性能。

`flight-main` 固定三层、关闭局部低云，依次拍摄 Y=1740 静止、从 Y=1233 升入主云和从 Y=3993 飞过云顶三段。两次上升每帧 8 m，各在终点停留 24 帧。输出 188 张原图，并在 `frames.csv` 记录 `McShot/CloudNearBand`、`CloudView`、`CloudDistance` 和 `CloudTraceKm`，校验 0 到 4 的近场分级全部生效。连续帧分析使用 `--take clean`。

计时模式每个机位先稳定 30 帧，再在不读回图片的连续 40 帧上计时，最后保存一张独立截图。`frames.csv` 保存原始采样，`gpu-medians.csv` 保存每遍每机位，`gpu-paired.csv` 合并同一条件的两次采样后重算分位数。加载状态、区段数、光照路径、拍摄读回、曝光或条件切换不一致会报错。`gpu-warnings.csv` 另外标记 P95 超过本次中位数 1.4 倍，或同机位同条件多次中位数最大值超过最小值 1.15 倍的组。这是复测提示，所有慢帧仍留在统计里。避免用带警告的组断言微小收益。

使用 UE 5.8.4 原生源码编译时，改动 C++ 需要重建 MinecraftUEViewerEditor。只改 include 的 .ush 时走原生着色器缓存失效路径。更改材质节点、纹理输入或 Custom 表达式时需要重建四个区域材质。以下命令会写入项目 Content，运行后应复核被改动的资产。

```bash
engine="${UE_ROOT:-$HOME/Downloads/UnrealEngine-5.8.4-release}/Engine"
project="$PWD/ue-renderer/MinecraftUEViewer.uproject"
"$engine/Build/BatchFiles/Mac/Build.sh" MinecraftUEViewerEditor Mac Development -NoUBA -Project="$project"
MCUE_REGIONAL_CLOUD_ONLY=1 "$engine/Binaries/Mac/UnrealEditor-Cmd" "$project" -run=pythonscript "-script=$PWD/ue-renderer/Scripts/create_mc_materials.py" -unattended -NullRHI -nosplash -nop4 -nosound
```

### Mac 实机记录

M1 Pro、Metal、UE 5.8.4，Minecraft 26.2 的 PrismFoundry 实际存档副本。纯光栅高档，1280 × 720，内部分辨率 85%，关闭动态分辨率。加载 1,732 个区段后，等待待处理区段归零。MC (0.5, 78.62, 12.5)，第一行高度 66.62。偏航 135°，FOV 68°，晴天，种子 0，天气时钟 120 秒。以下数字为 GPU 帧时，数值越小越快。无法由它们得到键鼠到显示器的延迟。

`pair-saved` 保留手动全分辨率与 100% 的设置文件，两侧均复用云影，无局地水滴。跟随预设时实际为 Mode 0、96 / 6、云影上限 384，手动档为 Mode 3、384 / 24、云影上限 512。每个条件 80 帧。最后一列是主云渲染通道的中位数，另有阴影图、合成和天空等开销。

| 仰角 | 自适应 P50 / P95 ms | 手动 P50 / P95 ms | 帧时中位数减少 | 主云 ms，自适应 / 手动 |
| --- | ---: | ---: | ---: | ---: |
| 8° | 88.41 / 96.14 | 137.79 / 154.14 | 35.8% | 2.67 / 50.94 |
| 24° | 87.49 / 93.61 | 165.65 / 180.37 | 47.2% | 3.44 / 78.90 |
| 48° | 83.53 / 98.40 | 179.16 / 205.99 | 53.4% | 5.25 / 103.27 |
| 84° | 74.98 / 83.13 | 188.36 / 198.02 | 60.2% | 3.36 / 114.38 |

48° 同一条件的两张截图先取灰度均值，再比较两种模式。全画面绝对差均值约 1.27 / 255，P95 为 6 / 255。8° 时均值 3.80 / 255，P95 为 12 / 255，地面受光和云边能看出差别。不能据静帧推断运动时质量相同。

单看全分辨率光照路径，保留了两次独立启动各 40 帧的同机位对照。48° 的旧逐点追光总计 662.31 / 745.90 ms，主云 605.29 ms。新版复用云影为 175.31 / 203.23 ms，主云 97.90 ms。随后同进程对照也落在相近范围。不同时间的整机负载、频率和工作集会影响绝对耗时，应在同批内比较。测试旧全分辨率路径时另一次加载曾发生 Mac GPU 重启，驱动记录显示受影响的体积云命令被丢弃，缺少足以把故障归因到某条指令的证据。该中断没有计入数据。

`pair-real` 在同一进程中顺序切换自动混合、无云、无云、自动混合。两侧均关掉局部低云，各机位每侧取 80 帧。下表用合并后的原始样本相减，展示值再四舍五入。占比以开云时整帧中位数为分母。8° 的地面机位与其他机位的高度差为 12 m。

| 仰角 | 开云 P50 / P95 ms | 关云 P50 / P95 ms | 两侧中位数之差 ms | 占开云帧时 | 主云通道 ms，开 / 关 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 8° | 97.49 / 102.43 | 85.45 / 89.38 | +12.04 | +12.3% | 3.06 / 0.00 |
| 24° | 90.07 / 95.21 | 81.95 / 90.89 | +8.12 | +9.0% | 3.74 / 0.00 |
| 48° | 80.36 / 84.02 | 72.74 / 78.50 | +7.61 | +9.5% | 5.33 / 0.00 |
| 84° | 74.67 / 80.08 | 67.56 / 75.68 | +7.11 | +9.5% | 3.40 / 0.00 |

48° 的原生主云通道中位数为 5.33 ms，云影 2.09 ms，重建 0.16 ms，合成 0.31 ms。各通道中位数不具可加性。这个对照同时改变云影、天光和天空像素，适合估算玩家视角下的整体差异。与上面的手动对照来自不同次启动，应在各自实验内比较。

`pair-light` 单独改变云内照明。两侧固定 Mode 0、96 / 6、D=4.8 km、相同密度与噪声贴图。两侧均保留地面云影。逐点求太阳透射需要沿光线额外积分，实时材质复用已有的云影贴图，并按局部密度沿光向的变化补充小尺度明暗。

| 仰角 | 复用云影 P50 / P95 ms | 逐点追光 P50 / P95 ms | 主云通道 ms，复用 / 追光 |
| --- | ---: | ---: | ---: |
| 8° | 95.17 / 99.97 | 102.33 / 106.76 | 3.03 / 16.80 |
| 24° | 87.76 / 94.60 | 103.51 / 107.37 | 3.69 / 21.37 |
| 48° | 89.04 / 96.59 | 97.65 / 103.58 | 6.00 / 24.84 |
| 84° | 81.14 / 85.67 | 84.03 / 92.98 | 3.76 / 14.12 |

48° 时主云通道减少了约 76%，整帧中位数减少约 8.8%。复用后云底更暗，48° 两组画面平均灰度绝对差 6.06 / 255，P95 为 20.5 / 255。两组内部重复拍摄的差值均值分别为 0.31 和 0.35。该测试仍然读取三维噪声纹理，能定位二次光线的成本，不能据此声称纹理带宽没有影响。

同进程回放还分别隔离了固定采样、冰晶和异步调度。以下仍是纯光栅高档，每行是一次独立的四遍实验，每侧合并 80 个稳定区间内的样本。48° 仰视的对照为

| 比较项 | A 的 GPU P50 / P95 ms | B 的 GPU P50 / P95 ms | 主云 P50，A / B ms |
| --- | ---: | ---: | ---: |
| A 自适应，B 固定预设 Mode 1 | 92.55 / 102.68 | 176.57 / 191.25 | 5.82 / 98.30 |
| A 有卷云，B 关闭卷云 | 88.85 / 95.84 | 87.68 / 95.54 | 5.55 / 5.54 |
| A 允许原生异步，B 禁止 | 90.00 / 97.04 | 90.47 / 98.46 | 5.57 / 5.53 |

固定预设用 256 / 16、D=8 km 和逐点光照，自适应用 96 / 6、D=4.8 km 和云影复用。该差值包含分辨率、采样和光照路径三个因素。卷云开关不会隔离主云使用的噪声晶格。84° 的卷云组两遍中位数相差 18.4%，不足以判断小幅收益。

这台机器的 `CloudAsyncRHI=0`。虽然 `r.RDG.AsyncCompute=1` 且两侧都使用允许延后合雾的 VRT 模式，`CloudAsyncPreferred` 每帧均为零。两组实际均在图形队列，数据只能验证回退。要确认 GPU 队列重叠，需要在支持的设备上抓取 GPU 时间线。

另用合成湖景、1280 × 720、Mode 0 做了四次启动的分帧云影对照。固定太阳和时钟，按完整、分帧、分帧、完整的次序运行。将 `r.VolumetricCloud.ShadowMap.TemporalFiltering.NewFrameWeight` 从 1 改为 0.8 会启用稀疏更新。48° 机位的云影 P50 从 2.24 降到 1.00 ms，但整帧 P50 / P95 从 59.76 / 64.70 变为 61.69 / 67.37 ms。湖面平视第一组跨模式的灰度差均值为 24.50 / 255，两次完整更新之间为 0.43 / 255。湖岸明显变暗，云底出现规则纹理。保留完整更新。

在同一个 Y=1919 的穿云片段复核，使用下文的亮度区域和飞行路径。完整更新与分帧更新时，帧间亮度差的均值为 1.11 和 1.85，P95 分别为 3 和 7。差值超过 8 的像素占比从 0.43% 增加到 2.54%。分帧组静止时 P95 仍为 1，显示只测静止视角容易漏掉运动中的问题。

另将机位移到湖面上方，停在 (25.75, 123.5, −12.3)，偏航 67°、俯角 45.3°，时间锁定。768 × 432，取画面中央横向 [90,678)、纵向 [54,378) 区域。最后 7 对相邻帧的亮度差 P95，完整更新均为 1，分帧实验为 4、73、69、10、4、73、69。湖岸和湖水都存在大面积同步明暗变化。

### 负载升降

合成湖景的独立压力回放中，把 GPU 整帧目标设为 41.67 ms，以便这台机器能进入恢复区间。机位从 Y=68.9 到 Y=280 后回到原处，视角向下 8°。三段各留 30 帧稳定期、460 帧计时和一张独立截图。计时帧的 GPU 中位数依次为 42.24、27.41、42.15 ms。全程约 60.9 秒。以下时间从回放第一行起算，包括转场和截图。

| 经过秒数 | 视线 / 阴影采样上限 | 原生渲染模式 |
| ---: | ---: | ---: |
| 起始 | 96 / 6 | 0 |
| 24.910 | 128 / 8 | 0 |
| 26.721 | 192 / 12 | 0 |
| 38.789 | 128 / 8 | 0 |
| 39.125 | 96 / 6 | 0 |

这验证了持续压力和恢复时的切换。切档期间阴影和天空 AO 分辨率上限保持 384 和 192。41.67 ms 是实验目标。默认仍读取游戏目标。若把 60 Hz 整帧时间中的 10% 到 15% 留给所有云，约为 1.7 到 2.5 ms。这台 Mac 的 48° 实机回放没有达到该绝对预算。即使完全关云，现有测试场景的基础耗时也超过 16.67 ms。

### 穿云时的闪烁

合成湖景，960 × 540，每段 16 帧。丢弃镜头切换后的历史建立期。区域左右边界为宽度的 12% 和 76%，上下边界为高度的 12% 和 71%。按 Pillow 灰度计算相邻帧逐像素绝对亮度差，单位为 1 / 255。P95 是合并该段全部相邻像素对以后计算的分位数。每条移动路径都有相同的时间增量，运动补偿仅用于分析。

| 机位 | 冻结均值 / P95 | 移动均值 / P95 | 光流补偿后均值 / P95 | 静帧平均图的高频标准差 |
| --- | ---: | ---: | ---: | ---: |
| 旧 1∶8 回归，Mode 1 | 2.813 / 13 | 2.525 / 9 | 2.514 / 9 | 1.05 |
| 同一压缩机位，自适应 | 0.095 / 1 | 0.911 / 3 | 0.907 / 3 | 1.16 |
| 1∶1 主云，全分辨率手动 | 0.114 / 1 | 0.973 / 3 | 0.954 / 3 | 1.91 |
| 1∶1 主云，自适应 | 0.149 / 1 | 1.112 / 3 | 1.100 / 3 | 1.78 |
| 1∶1 加局部低云，自适应 | 0.099 / 1 | 0.498 / 2 | 0.499 / 2 | 1.15 |

主云静止机位为 (−640, 1799, −784)。移动从 Y=1919 开始，每帧移动 (2.40, 2.24, 3.04) m。两条低空轨迹均从 (−80, 209, −98) 静止观察，从 Y=224 开始每帧移动 (0.30, 0.28, 0.38) m。主云轨迹按 8 倍长度匹配美术空间中的运动。低空压缩版与局部低云使用不同的密度场，只有同一场景内的差异可以用来判断采样策略。

主云自适应下，把近场滤波关掉，移动 P95 从 3 升到 4。增强滤波后仍为 3，冻结画面高频标准差从 1.78 降到 1.67。高频包含空间细节和残留噪点，不能单独当作画质分数。相同路径的 10 / 14 / 25 km 近场视程在光流补偿后均值分别为 1.086 / 1.100 / 1.146，保留 14 km。上述数据只衡量局部连续性，静止云仍可看到细颗粒。

在手动 Mode 1 下保持 256 / 16、D=8 km、逐点追光与 100% 采样比例，只改变云内近场视程。以 Y=1799 冻结组为例，50 km 视程的常规区域帧差均值 0.327，P95 为 2。14 km 下降到 0.198 和 1。进一步取全宽、纵坐标 [164,244) 的地平线窄带，将 15 对相邻帧逐一分成 16 × 16 像素小块。最大块平均帧差由 8.30 降到 1.59。移动 P95 都是 4，差值超过 8 的像素比例从 0.325% 降至 0.064%。视程缩短会减少云隙中的远景。地面机位都使用 50 km。

同一条视线的短、中、长视程也做了单独复核。下表固定 Mode 0 为 96 / 8、D=4.8 km，固定 Mode 1 为 256 / 16、D=8 km。前者走原生重建，两者都使用逐点光照。统计为近场视程调整时的独立对照。

| 固定档 | 云内视程 km | Y1799 窄带最大块平均帧差 | Y2127 同项 | 移动时差值超过 8 的像素 |
| --- | ---: | ---: | ---: | ---: |
| Mode 0 | 50 | 5.14 | 5.27 | 1.205% |
| Mode 0 | 22 | 2.14 | 2.95 | 0.946% |
| Mode 0 | 14 | 1.82 | 0.98 | 0.798% |
| Mode 1 | 50 | 8.30 | 7.36 | 0.325% |
| Mode 1 | 22 | 2.41 | 2.95 | 0.103% |
| Mode 1 | 14 | 1.59 | 1.33 | 0.064% |

14 km 在两个机位的局部异常都较少。移动时 Mode 0 的区域 P95 分别为 5、4、5，不能由此认为每项指标都随距离缩短而改善。

另查静止画面的颗粒。取 Y1799、960 × 540，先对 16 帧求逐像素灰度均值，取全宽且纵坐标 [32,224) 的区域，划成 720 个 16 × 16 小块。以手动全分辨率画面的块内标准差小于 3 为条件，保留 478 块。各档都在这些相同位置拟合并去掉块内一次亮度平面，再统计残差。固定 Mode 0、50 km 时，残差标准差的 P90 为 7.95，标准差大于 4 的小块占 21.3%。改为 14 km 后为 3.07 和 2.3%。同场景的自适应为 2.29 和 0%，手动全分辨率为 2.22 和 0%。这些仅是颗粒的代理指标，也会受云边位置、对比度和自阴影影响。

### 近处是否还要使用历史帧

UE 5.8.4 的 `r.VolumetricRenderTarget.MinimumDistanceKmToEnableReprojection` 按重建时的云深度决定是否能复用历史。以 0、0.1、0.4、1 km 做相同设置的连拍，每次同一进程先拍云内、云缘、地面和移动，再拍转头与停住。以下机位与上面的纯光栅高档自适应相同。停住后的定义见下一节。

| 最小重投影距离 | Y1799 亮度帧差均值 / P95 | 飞行 P95 | 飞行差值超过 8 的比例 | 急停后持续 ≤ 3 的首帧 |
| --- | ---: | ---: | ---: | ---: |
| 0 m | 0.156 / 1 | 3 | 0.424% | 4 |
| 100 m | 0.160 / 1 | 3 | 0.150% | 6 |
| 400 m | 0.715 / 4 | 3 | 0.147% | 7 |
| 1,000 m | 0.974 / 5 | 4 | 0.307% | 17 |

100 m 可以减少运动样例里的大幅变化，但没有同时改善静止和停下时的结果。保留 UE 的 0 m 默认值。连拍是独立回放，启动时的帧序列、抖动相位和曝光状态会变化，绝对帧数与单独加载的转向组可能有差异。

### 停住后还剩多少变化

固定光照方向、天气和模拟时钟。主云和低云每帧横移 1 m、偏航 2°、抬头 1°，第 16 张到达终点，然后停留 32 帧。地面组不平移，每帧抬头 3.2°。以最后 8 张的逐像素平均亮度为参考，只统计与参考帧不重叠的抵达帧至停住后第 24 帧。帧差包含亮度调节、抖动和重投影误差。另减去当前区域内有符号差值的平均数，观察局部偏差。这个处理只用于统计，不改变图像。

| 分组 | 抵达时 P95 | 第 4 帧 | 第 8 帧 | 抵达时整体偏移 | 去偏移后抵达时 P95 | 从此持续 ≤ 3 的首帧，原值 / 去偏移 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 主云自适应 | 7.25 | 4.00 | 2.75 | +4.39 | 3.64 | 6 / 3 |
| 局部低云 | 8.125 | 4.00 | 2.125 | +5.88 | 3.125 | 6 / 1 |
| 地面快速抬头 | 5.25 | 3.00 | 2.00 | +2.85 | 3.15 | 3 / 1 |
| 主云手动全分辨率 | 5.375 | 3.00 | 2.00 | +3.20 | 2.80 | 3 / 0 |
| 主云固定 Mode 1，50 km | 5.00 | 3.00 | 2.00 | +2.92 | 2.92 | 3 / 0 |
| 主云固定 Mode 1，14 km | 4.00 | 2.00 | 1.75 | +1.91 | 2.09 | 1 / 0 |

主云终点为 (−640, 1799, −784)，偏航 −46°，俯仰 8°。自适应的原始帧差比全分辨率多用三帧收敛。在转头时要同时看轮廓、相对运动和停住后的拖尾。整体亮度偏移不能单独归因于曝光或云历史。这里的帧数无法换算输入延迟。

### 气旋观测

在合成湖景强制成熟期，固定时钟 120 秒，MC 的 Y 为 100，Z 为 0。UE 逐帧记录与同一场模型的离线剖面一致。表中的近地风取距海面 10 m，垂直速度取 8,250 m，降水列为视觉权重。

| 东西位置 km | 中心附近气压 hPa | 南北风 m/s | 上升速度 m/s | 降水权重 |
| ---: | ---: | ---: | ---: | ---: |
| −68 | 989.88 | −33.97 | −0.08 | 0.336 |
| −32 | 964.49 | −44.82 | 5.01 | 1.000 |
| −21.5 | 949.88 | −40.18 | 2.03 | 0.075 |
| 0 | 938.00 | 0.00 | −0.79 | 0.000 |
| 21.5 | 949.88 | 42.86 | 2.03 | 0.251 |
| 32 | 964.49 | 47.50 | 5.01 | 1.000 |
| 68 | 989.88 | 36.66 | −0.08 | 0.408 |

勘察机位看整座风暴仍然昂贵。合成场景 Y=115,000 与 192,000、俯角 89° 的一次实测，主云中位数为 22.94 和 58.14 ms。这里只用于观察风暴轮廓。正常游戏的轨道过渡、区块范围与视线不同。

自然分支用合成湖景的真实 v30 地表列数据和默认概率做对照，世界种子为 0。没有指定气旋阶段或调高抽签概率。这个测试特意选择了命中的种子，只验证准入与冷却，不能据此推算玩家实际遇到台风的频率。

```bash
python3 -B ue-renderer/Scripts/preview_regional_weather.py --tier RasterHigh --seed 31698 --clock 600 --eye -32 100 4 --weather storm --pitch -14 --profile-gpu
```

| 改动 | 天气 | UE 记录的主云厚度 km | 气旋 |
| --- | --- | ---: | --- |
| 保持上面的命令 | 水面、雷雨 | 16.20 | ID 2270792109，成熟期，中心气压 938 hPa |
| `--eye 34 100 -6` | 陆地、雷雨 | 6.30 | 无 |
| `--weather clear` | 水面、晴天 | 2.35 | 无 |
| `--clock 1350` | 水面、冷却期 | 6.30 | 无 |
| `--seed 0` | 水面、普通雷雨 | 6.30 | 无 |

## 发布检查和回退

按功能分别验收。改材质和采样后，先用单云型固定剖面，再测混合、实机飞行和性能。回放应另开目录并保存测试条件。

| 玩家场景 | 检查方法 | 判断依据 |
| --- | --- | --- |
| 第一次使用实时档 | 不写两项手动采样，测试四个实时画质 | 内置主云启用时进入 Mode 0，压力和余量持续后分别降档、升档 |
| 旧设置升级 | 保留旧文件，临时用单次预览，退出后普通启动 | 设置保留，关云仍关，显式全分辨率回到 Mode 3 |
| 从地面飞到云上 | 分开测 Y209、主云底、云内和主云顶上方 | 原生体积雾注入只在有水滴时存在，进入和离开有迟滞，不凭空叠加云层 |
| 静止与运动 | 固定天气与曝光，连拍并保留原图 | 冻结区域帧差 P95 目标 ≤3/255，运动补偿和急停残差单列，检查空间细节 |
| 雷雨和特殊天气 | 同种子对照晴朗、陆地、水面、普通雷暴与强制气旋 | 关闭气旋不分配风暴网格。天然事件不能在禁止天气时生成 |
| 帧时和并行 | 同一场景，用无截图读回的稳定帧统计两遍结果 | 统计 P50、P95 与警告。只有硬件队列时间线才能证实并行重叠 |

发生问题时，调试控制台可用 `mcue.Clouds.Local 0` 单独关闭局部低云，用 `mcue.Clouds.Adaptive 0` 回到固定预设，用 `mcue.Clouds.AsyncCompute 0` 撤销云的异步请求。用 `mcue.Weather.Select cyclone off` 排除特殊事件。内部回归可用 `-VoxCloudScaleMode=0` 对比压缩版，`-VoxCloud=legacy` 使用更早的材质。两者覆盖的内容不同。退出测试进程即可去掉这些临时覆盖。

### 适用范围

- 画面与帧时来自 Mac Metal。Windows 启动脚本有参数解析和转发测试，未在 Windows DX12 上运行 UE 或测量 GPU 队列。用户额外安装的 UDS/UDW 资产、硬件光追和其他 GPU 驱动需要单独验证。
- 主云和薄冰高云是不同的 UE 渲染路径。主云默认在天空材质前方合成。由高空向下看多层交叉时，无法从这两个材质取得逐像素深度排序所需的全部散射和透射。卷云厚度近似只负责穿过冰晶壳的连续性。
- 局部碎云是原生体积雾中的有界密度。极近处的形状受雾网格分辨率限制。强制样例用来检查飞行和合成，不能据此推断任意位置都有低云。
- 真实帧率还受地形、照明、体积雾、水面、分辨率、显存与 GPU 频率影响。性能目标与实测数据分开记录，未测量输入到显示的端到端延迟。
