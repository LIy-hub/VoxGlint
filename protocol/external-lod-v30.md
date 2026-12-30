# VoxGlint v30 外部远景数据契约

## 版本与来源

| 项目 | Minecraft 26.2 实装目标 | 同时核对的分支 |
| --- | --- | --- |
| Voxy | 0.2.19-beta，发布 JAR 的 `fabric.mod.json` 声明提交 `02dfb1b7a91cddd02891a057cdd38478ea195c26`。[官方发布包](https://modrinth.com/mod/voxy/version/LzyXnE51) · [官方源码](https://github.com/MCRcortex/voxy/tree/02dfb1b7a91cddd02891a057cdd38478ea195c26) | `2622@91c96528bc458be0646ddda2564aa90baaf639e2` 是 26.2 的旧开发分支，标为 0.2.17-alpha。`dev@1db539c05e86e9d655f4ba4af1a349ef239c938f` 和 `263@5bf33350a1cc7bb7e2b5d947b236c56d878b8a7d` 的 `gradle.properties` 指向 26.3。 |
| Distant Horizons | 3.4.1-26.2，主仓库标签 `3.4.1@b2dd05e830b13a09b6d3b1a601ef93fd4f15be9d` 的子模块 `coreSubProjects` 锁定 Core 和 API `5767db3484192d34fe9fb2424505d04ddc2b66ef`。[官方发布包](https://modrinth.com/mod/distanthorizons/version/P7LAZZ88) · [主仓库](https://gitlab.com/distant-horizons-team/distant-horizons/-/tree/b2dd05e830b13a09b6d3b1a601ef93fd4f15be9d) · [Core 与 API](https://gitlab.com/distant-horizons-team/distant-horizons-core/-/tree/5767db3484192d34fe9fb2424505d04ddc2b66ef) | 主仓库 `main@bf80b72705cdcbceb4fd37a8f2c8d20547d72e72` 与 Core `main@78ca6274cb90605d9e83ccd023b47ae5a1d9f06d` 已转入 3.4.2-dev，并保留 26.2 构建配置。旧独立 API 地址要求登录，实装 API 源码在 Core 的 `api/`。 |

运行时先匹配发布版本，再检查实际挂钩是否生效。未知构建只可走已验证的路径。下列坐标基于表中发布提交，最终实现应该为新增的第三方引用补上同等精度的源码坐标。

| 来源 | 核对点 |
| --- | --- |
| Voxy 内存与维度 | `src/main/java/me/cortex/voxy/commonImpl/WorldIdentifier.java:101` 与 `:109` 从当前 `Level` 取 `WorldEngine`。 `common/world/WorldEngine.java:67–108` 的 `acquireIfExists` 通过活跃缓存和该世界的存储获取引用。坐标键高位 4 位为 LOD，之后依次为带符号的 Y8、Z24、X24，最末 4 位保留。`WorldEngine.java:15` 定义原生 LOD 0–4。 |
| Voxy 体素与增量 | `common/world/WorldSection.java:199–238` 的 32³ 索引为 `(y << 10) \| (z << 5) \| x`。 `common/world/other/Mapper.java:79–88` 的方块状态在位 27–46，群系在 47–55，光照在 56–63。天空光为光照低半字节，方块光为高半字节。 `WorldUpdater.java:24–66` 写入各层并派发 `WorldEngine.markDirty(WorldSection,int,int)`（`WorldEngine.java:119`）。 `WorldSection.java:134` 负责归还引用，`:223–230` 负责复制。持有引用只保护生命周期，快照还须检测并发写入。 |
| Voxy 数据库 | `common/config/section/SectionSerializationStorage.java:27–50` 使用上游 `SaveLoadSystem3` 反序列化和保存，`:76` 枚举位置。默认 RocksDB 实现位于 `common/config/storage/rocksdb/RocksDBStorageBackend.java:78–79,120–149,152–177`，列族为 `world_sections`、`id_mappings`，位置键走上游重排。通过存储对象补读，复用当前配置的后端、解压和映射。 |
| Voxy 原生绘制 | `client/core/VoxyRenderSystem.java:243` 的 `renderOpaque(Viewport,int,int)` 在 `:310` 进入包括透明面在内的管线。`client/mixin/sodium/MixinDefaultChunkRenderer.java:61` 使用 `GlTextureView`。26.2 发布包的这条绘制链路是 OpenGL。保留 Voxy 的摄取、存储及其 dirty 回调注册（`VoxyRenderSystem.java:132`），另行观察提交。远程世界复用该客户端实例的摄取与缓存，服务端可提供的数据以实际安装的上游能力为准。 |
| DH 官方 API | `api/src/main/java/com/seibel/distanthorizons/api/DhApi.java:111,149–155` 提供 terrain repo 和事件入口。 `api/interfaces/data/IDhApiTerrainDataRepo.java:49–106` 提供查点、查列与按层级查询，批量流式快路径使用 Core 的原始列。对于非热路径，优先使用官方世界、层包装器与就绪 API。 |
| DH 世界、DB 与远程流 | `core/src/main/java/com/seibel/distanthorizons/core/level/DhClientLevel.java:315` 取得当前世界的 provider。 `core/file/fullDatafile/V2/FullDataSourceProviderV2.java:146–149,180–210,453` 提供更新监听、添加和异步查询。 `core/file/fullDatafile/RemoteFullDataSourceProvider.java:111–145` 处理当前缓存与远端同步提交。SQLite 脚本 `core/src/main/resources/sqlScripts/0020-sqlite-createFullDataSourceV2Tables.sql:10–31` 定义 `FullData` 的复合键和 Data、Mapping、压缩元数据。使用 provider 的迁移、查询、解压与远程请求，遵循 FullDataSource 池的归还约定。 |
| DH 多层体素 | `core/dataObjects/fullData/sources/FullDataSourceV2.java:76,91,114,291–299,1376` 为 64×64 列，每列独立保留全部段。`core/util/FullDataPointUtil.java:50–69,161–170` 定义 ID32、长度12、相对最低 Y12、双光照各4。 `core/dataObjects/fullData/FullDataPointIdMap.java:97–99` 查群系和方块状态。 `core/pos/DhSectionPos.java:53,202–215` 为原生细节级偏移和基准坐标。零厚度、空列及 real air 的含义按该发布的 provider 实现区分。 |
| DH 原生绘制 | `core/api/internal/ClientApi.java:343–365,614–638,694–716` 汇聚主绘制、Iris 延迟和淡化两路，公开 render 事件未覆盖淡化调用。使用同一个所有权条件守住 `renderLodLayer(boolean)` 和 `renderFadePass(EDhApiMcRenderingFadeMode)`，涵盖 GL/Blaze3D，不取消客户端 tick、provider 或网络同步。 |

## 协商及会话

- v30 的控制共享内存增加能力位 28 `CAP_EXTERNAL_LOD_SHM`，其余能力及握手不变。Fabric 仅在有已验证的外部来源且 UE 发布该能力时创建映射。无外部来源时无该映射、扫描、解码或后台线程。
- Fabric → UE 类型 56 `ExternalLodShm` 只注册映射。正文 24 字节，包含现有 GUID 编码的 16 字节和 `u64 mappingBytes`，格式与类型 45 相同。TCP 只发送这条注册消息及既有材质字典请求/响应，不承载批量 LOD。
- 一个游戏世界通过现有 `World` 消息的 `worldSerial` 标识。连接及世界维度、资源重载、设置或 provider 身份变化时重新开启 `epoch`。同一连接的 epoch 从 1 递增，0 保留。快照必须同时匹配两者。切维度和断线清空旧场景。
- 选项为自动、内置、Voxy、DH。自动优先 Voxy，其次 DH，最后内置。显式选择的 provider 不可用时显示原因并使用内置。任一时刻只提交一个远景来源。源切换的准备阶段沿用同世界上一个可用布局，待新布局的首批 GPU 数据和掩码一同提交，再切所有权。同一来源的已知空白有效，数据缺失须进入覆盖统计。外部来源的缺失不伪报为该来源的 Anvil 命中。
- 原生绘制挂钩检查 VoxGlint 的世界输出所有权。handoff 前保留原生帧，VoxGlint 已持有场景后跳过已核实的原生绘制路径。断线、切回和原生恢复途中及时撤销跳过。Java 不切对方配置开关、不卸载实例，不接管后台生成线程。

## 共享内存

Windows 同一会话的单生产者单消费者队列。Fabric 用现有 `Win32SharedMemory`，UE 用现有按 GUID 映射的机制。下面所有整数为小端。头部对齐至 64 字节，大小固定 256 B。槽长 1,114,112 B，共 16 个，映射总长 17,826,048 B。只初始化头部和实际写入的记录。发布与消费计数、状态和原始页容量反馈均为自然对齐的 8 字节原子量。

| 偏移 | 字段 |
| --- | --- |
| 0 | `u32 magic = 0x444F4C56`（VLOD），`u32 version = 1`，`u64 sessionNonce` |
| 16 | `u32 headerBytes = 256, slotBytes = 1114112, slotCount = 16, reserved = 0` |
| 64 | `u64 published`，Fabric release 发布，UE acquire 读取 |
| 128 | `u64 consumed`，UE release 归还，Fabric acquire 读取 |
| 136 | `u64 viewerStatus`，UE release 发布，Fabric acquire 读取。高 32 位标识 epoch，低位标志 bit 0 已映射、bit 1 外部 Voxy 布局已提交、bit 2 外部 DH 布局已提交、bit 3 外部远景遇到内存背压、bit 31 流错误。 |
| 144 | `u64 voxyRawSpace`，可选反馈。高 32 位为正在接收的 Voxy epoch，低 32 位为原始页预算剩余字节。UE 在 release 归还每条记录之前 release 发布，并在事务释放旧页后刷新。其他来源和世界重置时写零。 |

Fabric 先 acquire 读取 `consumed`，确认本代 Configure 已归还，再 acquire 读取 `voxyRawSpace`。旧版 UE 始终保留全零，按原队列规则发送。若已收到有效反馈，后续全零或不匹配的 epoch 均等待该代反馈。高位匹配而低位为零表示已无额度。旧版 Fabric 不读此字段。反馈不授予绘制所有权。

新桥将两倍槽长记为一页预留量 R（2.125 MiB），覆盖原生 32³ 个跨度、每个跨度最多两个材质键及容器开销。每个在途槽先扣 R。扣除后至少剩 2R 时可读取新页，留出 R 给已发布页的更新。更新本身也按整页预扣，直到 UE 反馈真实剩余额度。UE 仍逐页核算真实分配和事务回滚。移除和重新配置无需原始页额度。

有原始页反馈时，纯移动预取在扣除在途槽后至少剩 10R 才能启动，给下一段行程留下余量。判断是否缩小保留带只看 UE 反馈的实际剩余量。低于 6R 时，从各层请求边界向外保留的距离由 256 格收至 64 格，恢复至 8R 时放宽。已发普通细页即使离开本层范围，在视锥内且距外圈不超过 32 格时仍保留。投影额外页、严格模式的原生回退页沿用全半径保留带。无反馈的旧接收端沿用 256 格和原有额度规则。

移动触发的驻留检查每次最多轮查 128 键。低额度时仍可发送移除，准备和发布前再次核实范围。回头后需要保留的键撤销移除，并保留尚未发送的更新。上游主动删除数据时按真实缺失处理。没有逐页父级 GPU 回执，不能仅因转身、缩放或传输完成就删除仍可见的子页。

保留带收紧期间，小幅转向、变焦或视点变化会独立标记一次复核。多个变更合并到当前轮查结束后，两轮由此发起的检查至少间隔 200 毫秒。最后一次变化后即使相机停住，后续工作循环仍会补查，空闲时不反复扫描。区块原点变化会重新检查正式请求范围，即使相机投影仍在复用。原先的预取页进入正式范围后按正常额度准入。

`RAW_LIMIT` 和 `DRAINING` 期间只轮查驻留和处理移除，生产端增量仍在 8,192 键的收件队列内合并。允许刷新后，优先保留已发布键的更新。未发布更新队列达到 8,192 个键时，额外的范围内增量在原有空间索引按每键一位标记，由正常分层搜索重新发现。读取前仍查最新世界状态，已消失的键按缺失处理。收件队列本身溢出时标记已发布页待刷，并在允许读新页后合并发起索引重扫。

客户端 `voxySelection.rawFlow` 区分等待当前配置的 `CONFIGURING`、不提供反馈的 `LEGACY`、可读新页的 `READY`、仅可刷新已发布页的 `DIRTY_ONLY`、因在途预扣暂不足 R 的 `DRAINING` 和反馈本身不足 R 的 `RAW_LIMIT`。若更新导致净占用持续增加，仍可能到达 `RAW_LIMIT`。未发页的更新保留在候选队列中，离开索引范围后可由下次索引重新发现。已发页的移除被取消时保留待刷标记。投影细化的独立预算由 `deferred` 累计记录。

仅 bit 1 和 bit 2 表示布局所有权。存在已提交的外部布局时，高 32 位始终归属该布局。新旧布局交接时，若新配置尚未接管，旧布局的 epoch 不携带新配置的背压。首次加载尚无外部布局时，若候选配置发生背压，UE 发布 bit 0、bit 3 和该候选的 epoch，所有权位均为零。背压解除且仍无外部布局时，恢复单独的映射位。

UE 将原始页、暂存区和渲染 Arena 的实际容量阻塞合并为 bit 3。游戏线程按世界、来源和 epoch 移交 Arena 状态，由工作线程统一写回。流错误、旧世界和旧代次不得触发新配置的警告。Fabric 只对当前配置匹配的标志显示建议，自动选择和指定来源均适用。`/voxglint status` 的 `externalLod.memoryPressure` 表示当前容量阻塞，`memoryAdvice` 提示减小远景半径。`backpressure` 仅累计传输环满次数。该标志不能推算实际覆盖半径，不会调整用户的预算或半径。旧端可忽略 bit 3，旧版 UE 未设置此位时不提示。

其余头部清零。队列初始读写计数为 0。对计数为 (n) 的记录使用槽 `n & 15`。生产者先取 `consumed`，若 `published-consumed == 16` 则本次暂缓，合并仍未发送的同键更新，给消费者留出空间。写满一条记录才 release 加一。消费者先 acquire `published`，校验后将记录解码或拷入有上限的自有存储，才 release 归还。已发布记录不可覆写。设备未接管或旧 epoch 的记录也须安全归还。任一端关闭映射前，先撤销生产或消费权限，再让持有者退出。读盘、扫描、压缩、解码和网格构建均不在 MC 主线程或 UE 的 GameThread/RenderThread 上等待。

UE 完成 v30 解码后，可在工作线程将 Voxy 的原生 `32×32` 列页保存为已知列位图、列偏移和 64 位跨度。跨度保留两个纵向端点、完整双光照、形态位、水面高度、方块及群系 ID。合法值超出紧凑格式的页使用完整字段数组。内存账本按实际分配计费，覆盖判定和网格构建从同一不可变页逐列读取。

## 槽记录

每槽一条记录，固定 48 B 头。记录定界于 `usedBytes`，剩余槽内容忽略。

| 字节 | 类型 | 含义 |
| --- | --- | --- |
| 0 | u32 | usedBytes，含头部 |
| 4 | u8 × 4 | kind、source、detail、flags |
| 8 | u32 × 2 | worldSerial、epoch |
| 16 | u64 | revision，在 epoch 内严格递增，从 1 起。配置记录使用 0 |
| 24 | i32 × 3 | originX、originY、originZ，Minecraft 轴和绝对方块坐标 |
| 36 | u16 × 4 | width、depth、height、entryCount |
| 44 | u32 | aux |

- `kind=1 Configure`。source 0/1/2 分别为内置/Voxy/DH。originY 是世界最低 Y，height 是世界方块高度。aux 为外部请求半径（区块）。其他几何字段为零。正文 `u16 utf8Bytes, u16 reserved=0`，接 1–256 B 维度资源 ID。Configure 可重复开启同世界的新 epoch。发送者先发布 Configure，再发布字典及数据。
- `kind=2 Dictionary`。entryCount 为条目数，每项 `u32 id, u8 type, u8 reserved=0, u16 utf8Bytes`，接 1–256 B UTF-8 键。type 0 为完整方块状态键，格式 `namespace:block[property=value,...]`，状态 ID 0 固定为空气，type 1 为群系资源键，群系 ID 0 为上游未存群系。非零 ID 由发送者分配，在同来源、同 epoch 始终指向同一键。字典跨槽延续。严格保留状态属性，通过现有 `ClipmapMaterialResolver` 及 51/52 查方块视觉、群系和透明水色。
- `kind=3 Upsert`。主键为 `(source,detail,originX,originY,originZ)`。每水平样本覆盖 `1<<detail` 格。`width × depth` 列按 Z 外循环、X 内循环。Voxy 原生 32×32 且 height=`32<<detail`，aux 低 8 位保留原生 child-existence 位图。DH 每个 64×64 原生数据区切为 8×8 页，height 为维度高度，原生 detail 不变，aux 为 0。entryCount=0。Voxy 和 DH 的原生细节编号均传原生列的横向格度，接收端不人为截断上游支持的层级。flags 位 0 表示由初始持久化补读产生，位 1 表示由增量提交产生，其他位保留。远端同步进入同一个 provider 的增量路径。
- `kind=4 Remove`。同 Upsert 键、范围及 detail，正文为空。只清理由该键提供的覆盖，保留仍然有效的较粗级或同一来源的邻页。字典和配置未使用字段置零。

每列以 `u16 spanCount` 起始。0 表示已知空列，`0xffff` 表示无覆盖，两者不带段。其余跟随 16 B/段的记录，按 yBegin 升序、闭开区间，不重叠。原始存在的空气光照段可显式编码。覆盖、段与水底的记录同时替换。

| 段内偏移 | 字段 |
| --- | --- |
| 0 | `u16 yBegin, yEnd`，相对于页 originY 的整块偏移，`yBegin < yEnd <= height`。DH 使用原生完整垂直区间，禁止把高度压成一个样本。 |
| 4 | `u32 blockStateId, biomeId`，引用前置字典。保留含水和带属性方块。 |
| 12 | `u8 light`，低四位天空光，高四位方块光。 |
| 13 | `u8 flags`，位 0 为有方块几何，位 1 为有水，两位可同时设定。其余位保留。 |
| 14 | `u16 waterTop4096`，0 为无水，1–4096 为最上方一格的顶部比例。名义水面 Y 为 `originY+yEnd−1+waterTop4096/4096`。紧邻上方仍为水时删除内部顶面。静止且暴露的满源顶面为 3584/4096。不同 y 段和干湿相间仍保留独立边界。 |

### 原生细页水面重建

控制能力位 29 `CAP_EXTERNAL_LOD_FLUID_CORNERS` 表示 UE 接受细页水面重建所需的方块属性。Fabric 仅在位 28 和 29 均可用时，将外部源 Configure 的 flags 位 0 设为 1，并允许后续 Upsert 的 span flags 位 2。内置源的 Configure flags 始终为 0。span flags 位 2 表示不含水且 Minecraft `BlockState.isSolid()` 为真，参与水角采样时排除该点。渲染几何与水体标志依旧独立。未协商能力时，两处新增位均为 0，已有记录字节数、字典和映射版本保持原样。

外部 detail 0 页以相邻有覆盖的同 Y 方块重建四个水角。头顶相连的水取整格高，露出的水用 `waterTop4096`，已知非固体干列取 0，固体不参与加权。按桥接近景的 `WaterCapture.corners`，高度至少 0.8 格的样本权重为 10，其余非负样本的权重为 1。邻接数据有缺口或来自较粗层时保留可证明的原生页高度。上方相接水柱和同高度水体内部不绘制接触面。

Upsert 只能按完整记录发布。32³ Voxy 路径可以无损合并同列相邻、状态群系光照和水标志完全相同的格。只有原生数据存在聚合时才保留其聚合结果。可用当前注册表及 near 水面算法推断流体高度，具有高度差的水线不可合并。更新字段、LOD/垂直段、覆盖与材质缺失分别进入统计，非法长度、坐标或字典引用不能污染上一份有效页。

### Voxy 原生模型

控制能力位 30 `CAP_EXTERNAL_LOD_VOXY_MODELS` 允许在同一共享环传输原生模型。它与位 28 一起协商，只作用于 Voxy Configure 的 flags 位 1。已有 Upsert 的段格式保持 16 B。Configure 所属模型工厂、资源和维度在该 epoch 内固定，任一变化开启新 epoch。

Windows SM6 支持 16,384 像素纹理时默认声明位 30。`-NoClipmapVoxyModels` 可用于关闭这项能力并对照旧远景路径。客户端只在实际选用 Voxy 后启动模型工厂捕获和图集上传。

模型记录复用 48 B 槽头。Source 为 Voxy，detail、flags、origin、width、depth、height、aux 均为 0。`count` 为记录的条目数，至少为 1。字典与模型须先公布，再公布引用它们的绑定、色值与页。记录按下表排列，无填充。

| 类型 | 单条正文 | 含义 |
| --- | --- | --- |
| 5 `VoxyModel` | `u32 modelId, u32 flagsA, u64 metadata, u32 staticTint, u32 face[6], u8 rgba[8160]` | `modelId` 为同工厂原生 ID 加 1，范围 1–65536。`flagsA` 低 4 位为原生着色模式，`metadata` 为原生 `ModelQueries` 位。`staticTint` 为 ARGB，在群系相关时填 0。六面按下、上、北、南、西、东。RGBA 为原生烘焙字节，四个 mip 从 16 到 2，单 mip 为 3×2 面图块的逐行交错数据，列为 `face>>1`，行为 `face&1`。 |
| 6 `VoxyModelBinding` | `u32 blockId, u32 modelId` | `blockId` 为已有状态字典的非零键。以模型别名复用同一纹理和面数据。 |
| 7 `VoxyModelTint` | `u32 modelId, u32 biomeId, u32 argb` | `biomeId` 为已有群系字典的非零键。为使用群系 LUT 的同一模型补入已查证的原生色值。 |

同一 epoch 内已公布条目不可修改，完全相同的重发允许。纯水继续由共享水面处理，含水模型的固体和水面均保留。对 Voxy 的每格投影，用 `quad_util.glsl` 规定的坐标轴、面范围及 1/64 格凹入深度。细分段还原为原生 `1<<detail` 网格的采样，等效的整面可继续贪心合并。面遮挡、同模型剔除、双面、邻格光、自身光、裁切及半透明按源数据执行。近景掩码与父子层归属沿用既有外部页规则。

页提交需要该页实际引用的模型、必须的群系色和 GPU 纹理。未就绪的更新保留同键已提交版本，并与缺少原生页分开计数。完成上传的模型应以增量图块复用同一 GPU 存储，画面与覆盖回执同发布。`ModelFactory.java:526–688`、`MipGen.java`、`block_model.glsl` 与 `quad_util.glsl` 对应固定的 Voxy 26.2 发布包，其他运行环境继续协商已有外部页格式。

## UE 消费与验收

### 材质准备与页提交

- UE 在新原生页进入网格和覆盖计算前，核对该页可见方块的完整状态键与需要染色的群系键。未准备的键走现有 51/52 材质查询，读取和排队不等待游戏线程。已收到的原生页仍受同一内存上限约束。
- 同一原生键的新页在材质未准备时保留已提交版本。未准备的新页不参与父页剔除，其他已准备页可以继续提交。远景来源和世界切换仍以实际 GPU 提交为准。移除页或开启新 epoch 时，相应待准备页一起失效。
- 确认无法解析的键和等待回复的键分开计入页级遥测 `UnavailableMaterialPages`、`WaitingMaterialPages`。待准备页的内存计入 `PendingMaterialBytes`。源未填写群系时，只在清水或需要群系染色的方块上阻止提交。未经解析的页不使用诊断色提交，也不计为严格覆盖。收到正确材质后，以最新原生页重新进入合批和上传。
- 页缓存、等待材质的页、已入队变更和事务保留的旧页共用原生页字节预算。容量不足时保留对应环槽，向生产端施加背压。满足顺序条件的已发布独立移除可回收空间，消费游标依旧按槽前进。`RawPageBudgetBytes`、`RawPageBytes` 和 `PeakRawPageBytes` 分别记录预算、当前用量和当前 epoch 峰值。`PageStoreByDetail` 按原生 detail 汇总已缓存页数及字节，合计对应 `Pages` 和 `PageBytes`。

### 高视距下的细页与邻接事务

- Voxy 以原生尺度和请求范围提供最粗页。基础遍历先发现各层请求范围内的页，按原生父盒的屏幕面积同时筛选独立的投影细化候选。各层额外的 128 格移动预取在第二遍发现。其中前方 64 格内满足投影细分条件的 d0 页可提前进入同一个预取队列，仍须让路给请求范围内的工作。新的范围请求可以中断预取，小幅相机变化合并到当前遍历结束后再处理。世界及资源 epoch 沿用现有规则。存储缺页保持未知。
- 严格精度、粗覆盖、可见细层和基础搜索合计每次最多取出 256 个节点。可见 d0、d1 分用 96、32 个候选位置，互借空闲的搜索步数。两层都有待选页时，连续 3 次 d0 后让 d1 一次。两层合计连续 3 次后给基础搜索一次读取机会。小幅移动沿用堆的排序起点，出队前按新视锥复核。大幅转身、移动 64 格或明显变焦时从新视角重新搜索。传送会同步清空原有的常规、粗覆盖和严格候选。
- 可见页按原生页包围盒到视线焦点的三维距离排序。d0 的焦点在近景半径处，d1 在其后 64 格处。向前飞行时依相邻两次相机更新的水平前进量再前移至多 64 格，焦点距离不超过该层半径。该排序不推断地表高度，也不假定近景区块已经加载。
- `voxySelection` 中 `visible` 对应 d0，`mid` 对应 d1。`*Walk` 统计各搜索实际取出的节点，`*Reads` 统计由相应队列发起的读尝试，`visiblePublished`、`midPublished` 统计从这些队列成功发出的页。相同页也可能由脏更新或其他队列先发出。`retentionChecks`、`evicted`、`evictionCancelled` 分别累计驻留检查、已发出的空间回收和失效撤回。`rawFree` 为本次反馈的可用字节，未收到反馈时为 −1。`prefetchCredit` 仅表示额度允许预取。上述计数不能代替 UE 的实际绘制和列覆盖回执。
- 原生页新版本改变父子遮挡或相邻水面时，相关面合为一笔发布事务。先限制进入同一事务的源变更，再开始计算网格。已认可的可见版本保留到关联页同时提交。CPU 暂存受 48 MiB 预算约束，达到边界要记录原因并及时停止累积未发布的新变更。需要多批上传的事务等待全部 staging fence 后才发布其绘制槽与覆盖。
- 事务超预算时整组回滚，再缩小变更组提交。单条变更的相邻依赖闭包本身超过预算时，保留当前可绘几何并继续处理独立页。候选启动空间阻塞在同一世界、来源和 epoch 的首个可绘页确认后重试。GPU 空间阻塞在已绘制几何退役、回收空间足够时重试。有效的更新代 Configure 可以越过排在前面的失效页。
- DH 请求 256–512 区块时按对应远景直径计算原生树根层级。根层级和更粗的输入仍保留原始跨度，用 `SuppressedDhPages` 单独计数。绘制、邻接遮挡、水面角点和已提交覆盖由可绘层级决定。这个高视距策略对应当前原生 QA 质量配置。
- DH 严格模式复用 Fabric 消息 46 的策略、半径和最大体素尺寸。Fabric 按 `maxVoxel=4/8/16` 选原生 detail `2/3/4`，搜索范围延伸到整圆并包含移动及邻接所需的余量。未与外圆相交的原生 64×64 区可以跳过，相交区仍以完整的 8×8 页发布。合规层优先进入初始队列，较粗的原生回退层继续在同一队列中获得工作位。游戏模式沿用 DH 原有质量范围和顺序。
- DH 严格请求发生变化时开启新来源 epoch。原生区离开保留窗或上游更新移除覆盖时才发送对应撤回。消息 46 和 SHM 的 `consumed` 仅能确认请求或传输进度，实际严格覆盖使用 UE 已生效的渲染回执。

Fabric 的发布签名、运行入口和逐项源码行号收录在 [Fabric 外部 LOD 实装核对](external-lod-fabric.md)。

- 二进制校验与状态更新在工作线程做，保持精细来源的页、字典与脏邻接。通过现有流式预算、优先队列和 PackedArena 的上传节奏提交，多边界共用 LoadedChunks 的真实已提交区段覆盖。父子层逐页交替，不能叠画。DH 不把垂直段倒灌进每柱单高度或整块垂直降采样。渲染前裁去被 near 已完整覆盖的页，交界面使用区段掩码。保留两种光照的输入精度。
- 内容完全相同的页重发推进流版本，计入 `DuplicatePages`。材质查询结果由内置与外源共用，坐标依赖按来源记录，外源材质补查仅刷新外源页。切回内置时先恢复 Anvil 预取，摄像机附近的内置布局实际提交后才交接画面。
- 至少在方块状态和群系查找时采用严格的完整键。未识别状态显式记录，并在视觉验收报告中列出代表样本和适用范围。已由上游 LOD 采样或压缩丢弃的细节不能反推。上游未提供的资源包、模组模型和 Vulkan 能力按具体运行结果核实。
- 水面共用 `McWaterMaterial.ush`、`McWaterOptics.ush`、`BridgeWaterSim` 的世界空间 FFT 与 P2 SLW 参数。所有远景来源使用同一光学路径。用足够的高度精度完整表达 14/16，内部接触面剔除和合批。保留位于透明水下的地形，使用同一底深透射、群系色、日夜天气和雾。近景泡沫、逐格交互和涟漪根据像素 footprint 连续退场，丢失的波浪斜率方差转入粗糙度。
- UE 从已提交的近景水面提取暴露块边界的两个线性色角点。三种远景水面在同层边界复用角点插值，并在边界外两格范围内过渡到该来源的群系基色。高度匹配防止交叠水层互借颜色。水色边界表由 UE 异步生成，原生 VLOD 页格式照常携带群系键。
- 近景与远景水面共用局部涟漪的法线梯度、降雨权重与屏幕覆盖衰减。
- Minecraft 26.2 的 `FlowingFluid.getOwnHeight` 原本以 `amount / 9` 计算，`FluidRenderer.tesselate` 在暴露顶面再减 0.001。旧 `SectionMeshEncoder` 直接透传顶点，故基础满源约为 0.887889。工程要求的 14/16 是 VoxGlint 桥接近景和远景共用的满源高度，需要连同近景水面元数据一并定标。流动坡面、高一格仍有水以及同源掩码交界仍按各自几何处理。
- Fabric 与 UE 各有协议边界、尺寸、线程租约/背压、同世界切换、跨世界失效及水上/水下层测试。Fabric 使用真实版本 JAR 验证注入与发布签名。UE `BridgePerfCommand` 与 `FBridgeLodContract` 应分别暴露源、页状态/字节、覆盖、延迟、合批与上传指标。运行时画质与性能按实际验收记录，自动化格式测试不能代替实机证据。

在仓库根目录运行 Java 检查、UE 构建和 D3D12 自动化测试。

```powershell
.\tools\Test-ExternalLod.ps1
```

已有 Gradle 缓存时可加 `-Offline`。可用 `-EngineRoot`、`-GradleUserHome` 和 `-OutputDirectory` 明确指定本机路径。提供 `-VoxyJar` 和 `-DhJar` 会额外核对两个实际发布包的签名。

实机测试先在 `/voxglint far` 选来源和半径，使用 `/voxglint perf 10` 保存 Java、JFR 和 UE 采样。对照 `lod_telemetry.jsonl` 中的 `ExternalLod`。源和提交源一致表示该源已有数据进入 GPU。请求半径、上游已知列和相邻页样本需要同时检查，首批提交仅表示初始可绘制。
