# 原版 PBR 纹理覆盖与特殊材质清单（Minecraft 26.3）

本页仅是**静态资源和模型引用的离线审计**。不等同于方块种类数、实机渲染覆盖、运行时渲染层、材质画质验收或全版本覆盖。当前普通纹理类别完整并不意味着原版所有材质均有内置 PBR。

## 当前结果

实际官方客户端的 `assets/minecraft/atlases/blocks.json` 声明包含一个 block 目录、一个 entity/conduit 目录、两个独立 entity 资源，共 **1,309 个 sprite**。现有候选内置 PBR 清单 **505 项**，占 atlas 38.58%。在固定的下述规则下，普通类共有 **438 项**，已有 438 项（100%），没有待补普通类。另有 67 项已覆盖特殊类别：动态/状态类 60、植物类 4、自发光状态类 1、透明类 1、动画类 1。特殊材质的已有映射仍保留，不能因此推断已通过实机验收。

未覆盖的 804 项按互斥主类归属如下；完整的逐纹理清单、源路径、解析面所属方块、粒子引用、alpha、尺寸、动画及语义标签见 [pbr-inventory-26.3.json](pbr-inventory-26.3.json)。

| 待处理主类别 | 数量 | 处理原则 |
|---|---:|---|
| 透明/半透明及光学体积响应 | 58 | 遮罩、折射、体积、深度排序、原色及混合方式独立核对 |
| 动画 | 48 | 按真实动画帧、插值与时序，不把多帧图当静态 16×16 |
| 自发光及发光状态 | 75 | 黑暗环境中实测发光纹理/区域及开关状态，避免整块过亮 |
| 动态/实体及状态特定模型 | 269 | 方块实体、状态切换、运动几何、实体材质路径另设验收 |
| 植被及薄片植物 | 192 | 保留 alpha 边缘、生物群系染色、植被面/透光响应 |
| 其他 cutout 结构 | 124 | 薄结构、局部纹理、开孔、几何遮罩与滤波稳定性 |
| 覆盖层/调试资源 | 36 | 不进入普通地形 PBR；除非有明确的独立功能需求 |
| 仅粒子引用 | 2 | bamboo_fence_particle / bamboo_fence_gate_particle，不当作地形面 |
| 非标准尺寸、不可见 alpha、无模型引用等未被前置主类吸收的项目 | 0 | 仍有跨类尺寸等属性，见 JSON；零项不是不存在非标准尺寸 |
| **合计** | **804** | 所有 atlas sprite 均有且仅有一个主分类 |

在整个 atlas 中，实际非 16×16 的 texture 有 106 项，包含动画、实体等；实际含 animation 字段有 56 项。这些属性和上表主类别允许重叠，不能再计入总数。

## 分类规则和复现口径

1. 从客户端 ZIP 的 atlas 声明逐项展开目录和独立源；遇到未知 atlas source 类型直接报错。不是把整个 textures 文件夹或 UI/item 图标视为地形。
2. 从 blockstate 的 variants/multipart 引用模型，继承 parent 的 textures/elements；仅以最终元素 face 的绑定作为几何证据。解析 #别名、对象形式 sprite/force_translucent、以及有对应局部 texture 键的合法裸别名（例如 heavy_core 的 all）。particle 另计；当前未发现未解析父级/面绑定或 atlas 外的已解析面引用。并非真实游戏静态 mesh 的运行时追踪。
3. 每个 sprite 首先独立得到 intrinsic_category；然后已内置的记录覆盖标记 category=covered。普通分母由所有 intrinsic_category=ordinary_candidate 的行决定，不随新增烘焙名单变化。这样不会把已完成的特殊纹理算进普通分母。
4. 排它主类优先级：实体 atlas 路径 → 调试/覆盖 → 语义光学、force_translucent 或 PNG 中间 alpha → 顶层 animation 字段 → 发光/状态 → 动态/实体状态家族 → 无静态面证明（仅粒子/未知运行时）→ 非 16×16 → 植物/二值 cutout → 不透明普通。附加字段保留跨类事实。动画元数据须含 animation 键；仅存在 .mcmeta 并不证明动画（例如叶片的 mipmap_strategy）。
5. 光学包括 glass、普通及霜化 ice、water、lava、honey、slime、powder_snow、daylight detector；并不声称每项都在实际引擎使用同一 translucent render layer。源模型对红石线和 tripwire 的 force_translucent 也被记录。整个红石灯/铜灯/重生锚发光状态家族纳入状态处理，即使未点亮贴图可以单独烘焙。
6. TNT、活塞、门式/实体驱动相互作用特例、potent_sulfur、末地门框、观察者、中继器、比较器、刷怪箱、保险库、床、告示牌、展示架、潜影盒、发声/读书/附魔实体和含书状态等按动态或状态特定家族审查。普通工作站、容器固定外壳、蜂箱、静态木门/活板门和固定外壳贴图仍可归普通，支持真实面、16×16、不透明的必要条件。
7. 显式普通实体材料例外：packed_ice / blue_ice、全部 coral_block/dead_coral_block、moss_block/pale_moss_block、grass_block_top/side/snow（overlay 仍 cutout）、蘑菇实体方块/杆、nether/warped wart block、干海带方块各面、下界木茎静态顶/去皮纹理。名字含 ice、coral、moss、grass、stem、mushroom 并不自动等于特殊。下界木茎动画侧面仍受动画规则。
8. 以上语义判定是保守、可见的名字家族规则，不读取运行时 RenderType；分类可通过模型/源码及实际图集跟踪证据修订。不能为了提高百分比改变分母。JSON 逐行记录主分类、同一条目独立固有类别、规则理由、实体/尺寸/alpha/动画标记和面引用。

从项目根目录重跑：

```bash
python tools/report_pbr_inventory.py /path/to/official-client-26.3.jar --output docs/pbr-inventory-26.3.json
python tools/test_report_pbr_inventory.py
```

默认使用当前 `bake_vanilla_pbr.NAMES`；如需审计历史候选名单可提供 `--names <whitespace-separated-text-file>`。报告只保存源文件名及可核查引用/属性，不复制客户端原版颜色图、不提取第三方纹理。要求 Python/Pillow，默认烘焙清单还依赖 NumPy。正式实机验收按 [vanilla-pbr.md](vanilla-pbr.md) 固定场景、镜头、光照、雨天、近远距离及移动路线执行。
