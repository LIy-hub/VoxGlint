# 五格落水双轨审片　V01 / V07

这段回放检查深水入水时的水冠轮廓、碎滴轨迹、泡沫和 TSR 帧间变化。复用 FluidImpactScenes 的实体自由落水，盔甲架从 (3.5, 156.875, 0.5) 直落到约 151.875 的水面。侧视和俯视分别在独立的落水事件中拍摄。先等实际水面恢复安静，再触发 Java 场景。MC 视角、测试存档和高画质配置都由隔离的试验目录持有。

## 接入

1. 在组装目录接入 F4.6E、已有 review 修正、stage-e 水体入口、4b43be3 的交互场景与驱动，以及 F46QA 的 f46qa-live.patch。共享 Trial 必须已支持 FluidImpactScenes 的独立选择。
2. 引入本提交新增的文件。以下命令在组装仓库根执行。补丁只为此审片增加五处文件接线。若共享代码已改动，按补丁中保留的语句定位，不覆盖后续修改。

```powershell
git apply --check ue-renderer/Tests/ImpactSequenceStageE.patch
git apply ue-renderer/Tests/ImpactSequenceStageE.patch
```

3. 在开发版编译 BridgeImpactSequence.cpp 和接线，确保已生成新版水花材质和旧 Niagara 资源。普通 Trial 不传审片开关，Shipping 排除采集代码。只有开发版加 -BridgeImpactSequence、-BridgeRippleProbe 指定目录、合法 -BridgeImpactMask 并收到该目录的 impact-sequence.txt 才会采集，文件内容仅接受 side 或 top。不要同时启用原有自动截图审计。
4. 在统一调度的非性能窗口先跑短串。输出必须是新目录。每条版本与分辨率组合独立启动一次 MC 和 UE，继承 Trial 的孤立存档、GPU 温度守卫与退出清理。目录中包含游戏副本，完整矩阵前应核对磁盘余量。

```powershell
python -B ue-renderer/Scripts/run_fluid_impact_visual.py --output D:/QA/impact-pilot --takes ALegacy@67,B@67 --views side
python -B ue-renderer/Scripts/run_fluid_impact_visual.py --output D:/QA/impact-matrix
python -B ue-renderer/Scripts/run_fluid_impact_visual.py --index-only D:/QA/impact-matrix
```

第三条命令只读已录制日志、原图与计划，重建 index.json 和 index.html，不导入游戏驱动。可把这两个文件与各版本同名子目录下的 PNG 按原相对位置一起复制给查看者。若需重建，额外保留 plan.json 和各目录的 ue.log。原始输入哈希、命令行、画质详情和失败日志也应留档。

## 配置与消融

统一 1600 × 900 SDR 输出，High 档，沿用 Trial 的无硬件光追、24 FPS 上限和 FFT 关闭，固定曝光、无运动模糊、动态分辨率与生成帧关闭。High 表中默认内部比例为 67%，另外拍摄原生 100% 和更低 50% 两个 B 版本，三组均走 TSR。以稳定窗口内实际观测的输入和输出尺寸为准，允许 2 像素取整。这里的 High 带上述试验控制量，不能代表完整发行预设。

| --takes 的名称 | 画面控制 |
| --- | --- |
| A@67 | 保留原水面粒子预设，记录生效值，关闭新版交互 |
| ALegacy@67 | 额外打开原水花，要求旧 Niagara 在入水帧成功创建一次 |
| B@67 | 开启新版交互、流图 2、泡沫 1 和输运 3，要求水冠、立体滴、像素滴都有提交 |
| BCrown@67 | B 只绘水冠片，包括符合条件的二次回弹 |
| BDrops@67 | B 只绘立体滴和像素滴 |
| BBody@67 | 可选。B 只绘立体滴 |
| BOff@67 | B 清空水花绘制项，保留水面、泡沫、实体、原模拟和二次反馈 |
| B@100、B@50 | 比较不同内部像素下的细滴、拖影和闪烁 |

默认矩阵共 8 轮、16 段。自选 --takes 用英文逗号连接，--views 支持 side、top。B 内部在绘制包排序前筛选几何，避免关水冠后连带改变滴落初速与出生时间。BOff 适合对照水花几何的可见贡献。A 和 B 还会有流图、泡沫等配套差异。独立复放的实体 ID、随机种子和速度采样可不同，不能把逐像素相减归因为单项改动。

## 证据与失效条件

- 游戏线程在真实实体入水分支记录事件，包含落点、实体 ID 和渲染器采用的接近速度。每帧附带 GFrameCounter、模拟时钟、平台时钟、引擎 dt、视角、最后观测的内外尺寸、实际开关、旧特效创建数和提交的几何数。几何提交数量不能说明遮挡后的可见像素。
- 只在主游戏视口 OnViewportRendered 时提交异步读回。读取游戏视口场景，未包含后续桌面合成。回调与记录的 GT 帧号必须一致。支持 BGRA8 和 SDR A2B10G10R10，后者截取高 8 位颜色，透明度归一到不透明。保存原始输出尺寸的 PNG，无插帧、无超采样。每轮最多 96 帧，入水后保留 1.35 秒模拟时间，未入水也有上限。完整录制期间禁止与性能计时合并。
- 从排队到 PNG 编码完成共享 6 个槽位。单个 32 位像素平面约 5.49 MiB，6 份 GPU 读回或 CPU 图像各约 33 MiB 的名义像素载荷，另计驱动对齐、编码临时空间和延迟释放。队列满时标记 skipped，不等待 GPU、不主动 FlushRenderingCommands。缺帧、异步失败、错位、超时和不支持的格式会中止有效证据生成，原日志与现有 PNG 保留。这里没有实测内存或性能结果。
- 只接受连续原帧、单次实体入水、相机稳定、无时钟回跳、配置与实际几何吻合的片段。检查落点、垂直速度、残留几何、事件前后时长、文件解码与尺寸、整段落点冻结。索引按采样顺序保存 PNG 路径与 SHA-256，并保留各自相对入水时间、相邻模拟步长、采样间隔和重复落点帧标志。实际视觉峰值需在零点后查看。时间基准是游戏事件，无法推定 GPU 呈现时刻。
- 在本机打开 index.html。双轨按相对时间选最近实帧并显示偏差。可切换左右版本、点击帧差曲线、逐帧和 ⅛ 至原速慢放。查看器同步等待两张原图解码，慢盘可能放慢播放。落点与背景为固定矩形，坐标写入索引。RGB 帧差含运动和光照变化，只用于定位可疑帧。
- 这段只覆盖深池竖直落水的固定侧视和俯视。不覆盖真人第一人称、斜入、浅滩、靠墙、漂冰、切档、跨区块和正式性能比较。C 需要更细的真实局部曲面与折射参考，本轮没有制作。查看器放大不算 C。

## 本分支验证

```powershell
python -B ue-renderer/Scripts/test_fluid_impact_visual.py -v
```

五组离线测试通过。覆盖 7 种模式 × 2 个机位 × 3 档输入的合成记录，另验证错误档位、无效事件、漏帧、重复入水、错误几何、相机漂移、时钟异常、冻结、缺图、错尺寸和启动日志回显。图片为临时小图，测试结束自动清理。Node 语法检查和轻量模拟 DOM 的前后定位、机位切换、版本切换与四分之一速播放通过。补丁已在 stage-e、当前 BridgeQuality、4b43be3 水花实现与 f46qa-live 驱动的临时副本上用 git apply --check 验证。未启动 UE、MC、GPU 和编译，未用真实浏览器审片。真实场景、读回格式、性能和美术结论均待集成后验证。
