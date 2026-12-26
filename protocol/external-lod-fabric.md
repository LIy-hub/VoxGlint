# Fabric 外部 LOD 实装核对

版本、能力协商与二进制布局见 [v30 外部远景数据契约](external-lod-v30.md)。Fabric 进入一个已经收到 UE 场景就绪确认的世界后启动采集。连接只注册一次类型 56。资源重载、维度、世界、设置或原生数据源身份变动会在该连接内递增 epoch。无受支持的来源时无需注册 VLOD 映射或启动采集线程。

## Minecraft 26.2 的版本边界

2026 年 12 月 10 日复核了官方仓库的默认分支。Voxy `dev` 的 `1db539c05e86e9d655f4ba4af1a349ef239c938f` 声明 Minecraft 26.3 和 Voxy `0.2.21-beta`，渲染入口、Sodium 注入、模型工厂及存储解码均有变动。DH `main` 的 `bf80b72705cdcbceb4fd37a8f2c8d20547d72e72` 仍包含 26.2 的 Fabric 构建配置，版本为 `3.4.2-dev`，其 Core/API 子项目指向 `78ca6274cb90605d9e83ccd023b47ae5a1d9f06d`。

26.2 桥接运行时按发布版本启用注入，当前核验对象为 Voxy `0.2.19-beta` 与 DH `3.4.1`。未识别的版本沿用外部来源不可用时的仲裁逻辑。开发分支须随实际发行包重新核验签名、注入和实机接管后才能加入支持范围。 [Voxy dev](https://github.com/MCRcortex/voxy/commit/1db539c05e86e9d655f4ba4af1a349ef239c938f) · [DH main](https://gitlab.com/distant-horizons-team/distant-horizons/-/commit/bf80b72705cdcbceb4fd37a8f2c8d20547d72e72) · [DH Core](https://gitlab.com/distant-horizons-team/distant-horizons-core/-/commit/78ca6274cb90605d9e83ccd023b47ae5a1d9f06d)

独立 API 项目的无登录访问会转到 GitLab 登录页。26.2 发行版的 API 核验采用主仓锁定的 Core `5767db3484192d34fe9fb2424505d04ddc2b66ef` 中的 `api/` 源码，并与实际发行 JAR 的签名对照。 [独立 API 项目](https://gitlab.com/distant-horizons-team/distant-horizons-api)

## Voxy 0.2.19-beta

下表路径相对于官方提交 `02dfb1b7a91cddd02891a057cdd38478ea195c26` 下的 `src/main/java/me/cortex/voxy/`。

| 引用 | 官方源码位置与用途 |
| --- | --- |
| `VoxyCommon.getInstance`、`WorldIdentifier.of(Level)` | `commonImpl/VoxyCommon.java:61`、`commonImpl/WorldIdentifier.java:92–98`，获取客户端实例和当前维度的 Voxy 世界标识。Level 的构造器通过 `commonImpl/mixin/minecraft/MixinWorld.java:20–42` 安装该标识。 |
| `VoxyInstance.getNullable/isRunning`、`activeWorldLock`、`activeWorlds`、`WorldEngine.acquireRef/releaseRef` | `commonImpl/VoxyInstance.java:22,29–30,99–133,287–289`、`common/world/WorldEngine.java:176–188`。发现阶段只找已有引擎。用原生读锁校验身份并短暂借用世界引用，然后释放读锁并读取或枚举。原生闲置回收和关闭在对应写锁下检查引用并释放引擎，见 `VoxyInstance.java:190–215,224–270`。 |
| `WorldEngine.storage`、`sectionTracker`、`getMapper`、`acquireIfExists(long)` | `common/world/WorldEngine.java:27–29,42,82–85`。复用原生加载、反序列化与二级缓存。原生层级和坐标位见同文件 `:15,91–108`。 |
| `ActiveSectionTracker.loadedSectionCache`、`locks`、`VolatileHolder.obj` | `common/world/ActiveSectionTracker.java:21–39,57–64,72–124,171–176`。依附现有分桶读锁，读取活跃且由上游标记过的键。持锁期间只获取键与状态。 |
| `SectionStorage`、`IStoredSectionPositionIterator.iteratePositions` | `common/config/section/SectionStorage.java:7`、`common/config/IStoredSectionPositionIterator.java:6`。`common/config/section/SectionSerializationStorage.java:27–50,76–78` 枚举实际数据库键并走上游解码。RocksDB 的存储结构与层级枚举位于 `common/config/storage/rocksdb/RocksDBStorageBackend.java:78–79,120–149,152–177`。上游 Redis 后端在 `common/config/storage/redis/RedisStorageBackend.java:35–36` 拒绝枚举，当前会报告来源错误并切换可用来源。 |
| `WorldUpdater.insertUpdate`、`VoxelizedSection`、`WorldEngine.acquire(IIII)`、`markDirty(WorldSection,int,int)`、`WorldSection.release` | `common/world/WorldUpdater.java:13–89,94–153`、`common/voxelization/VoxelizedSection.java:7`、`common/world/WorldEngine.java:72–75,119–130`、`common/world/WorldSection.java:134–141`。原函数作用域内为写入前取得的 section 增加活跃写者计数，归还和异常路径成对结束。观察现有 dirty 调用而保留 Voxy 自己的回调。 |
| `WorldSection.key`、`copyDataTo(long[])`、`getNonEmptyChildren` | `common/world/WorldSection.java:45–49,199–238,243–280`。成功借用 section 后，复制 32³ 原始数组和子节点位图，并通过写者计数与代际确认一致性。更新期间遇到的键留待重读。 |
| `VoxyConfig.CONFIG/subDivisionSize`、屏幕细分 | `client/config/VoxyConfig.java:28,35`、`client/core/rendering/hierachical/HierarchicalOcclusionTraverser.java:195–213,229`。官方 `src/main/resources/assets/voxy/shaders/lod/hierarchical/screenspace.glsl:55–128,194–197` 投影父节点八角，比较面积与像素阈值。`traversal_dev.comp:99–135,182` 给出最近点 XZ 欧氏距离和原生遍历入口。 |
| `Mapper.getBlockStateFromBlockId`、`getBiomeEntries`、`BiomeEntry.biome` | `common/world/other/Mapper.java:79–88,245–247,301–313,414–421`。位布局直接解出原生 block ID、biome ID 和双光照。方块状态序列化为完整属性键，群系使用原始注册表键。 |
| `VoxyRenderSystem.renderOpaque`、`Viewport`、`UploadStream.INSTANCE.tick` | `client/core/VoxyRenderSystem.java:243–254,287–329`、`client/core/rendering/Viewport.java:13`、`client/core/rendering/util/UploadStream.java:137–176`。确认 UE 提交后，短路该 OpenGL 绘制入口，并在入口实际触发时继续回收已有上传。用户切回原生模式后入口自动恢复。 |
| Voxy 原生冷区摄取 | `client/mixin/sodium/MixinRenderSectionManager.java:59–85,93–128` 在 Sodium 区块加入、移除及 section 上传时驱动摄取。`client/mixin/minecraft/MixinClientLevel.java:51–83` 在原生区段边缘变更为空气时补更新。UE 跳过原生地形绘制期间，Fabric 使用已收到的区块和光照事件填充同一个 Voxy 摄取服务。 |
| `VoxyInstance.getIngestService/isIngestEnabled`、`VoxelIngestService.rawIngest/getTaskCount/processJob` | `commonImpl/VoxyInstance.java:88–90,283–289`、`client/VoxyClientInstance.java:81–83`、`common/world/service/VoxelIngestService.java:24–56,180–182,209–234`。Fabric 沿用上游开关、支持的世界和异步队列。复制只在客户端 tick 进行，原生后台任务处理完成才允许提交同区段的新快照。上游队列长度对应 `common/thread/Service.java:57–58`。 |

Voxy 0.2.19-beta 的联机数据入口是 Minecraft 正常收取的区块与光照。Sodium 回调从 `ClientChunkCache` 取得完整 `LevelChunk`，交给原生摄取线程建 mip，并写入按服务器地址或 Realms 实例分区的客户端缓存。未到访远区的数据来自已有 Voxy 库或显式导入。原版登录包回调负责初始化会话，对应 `client/mixin/minecraft/session/MixinClientPacketListener.java:11–18`。客户端缓存路径见 `client/VoxyClientInstance.java:105–129`。

### Voxy 高视距投影读取

入口复用 `WorldBridge.captureCamera` 的真实眼位、前向、上向、投影矩阵和像素宽高，使用最新一份相机样本。客户端合并普通姿态更新，场景、传送或视口变化立即发布。后台以最后采用的投影姿态为阈值基准，累计小步移动和转向仍能刷新投影。工作线程使用 `VoxyConfig.subDivisionSize` 的实际值以及父节点八角投影逐层筛选，另按请求半径判断 XZ AABB 最近点。既有水平读带继续提供启动和近景衔接。接管时没有原生 Hi-Z，选择以视锥内的几何投影为准。

严格 4／8 格模式按区块对齐的圆心遍历整个验收圆。目标原生层的库索引到达后立即重扫独立的必需页队列。目标层缺页时查找实际存在的更细后代。首波仍可先发布粗页，之后每选择四页必需数据便让普通或投影页推进一次。两个基础队列共用原有待发上限，移动和脏键可启动补扫。

DB 与活跃区段按原生 512 格根节点建立键位图。索引范围跟随水平位置，转头、调整视野或升降均使用现有索引。单个索引线程分层交接，仍由已有外源工作线程执行 dirty、原生快照与 SHM 发布。索引能表示没有已知父页的子树，缺失区段保持未知。原生子占用位只描述非空状态，见 `common/world/WorldSection.java:233–253`。

额外投影页受待发队列、最多 512 份额外页和 24 MiB 累计页编码字节的初始准入限制。已发布页仍刷新 dirty，字节统计随新版本更新。圈内转头和缩放保留已发投影页，越过水平保留范围走现有 Remove。v30 的消费游标和 epoch 确认无法确认单个父页已经在 GPU 生效。`externalLod.voxySelection` 给出相机采样、DB 层扫描、根节点、待发细页、额外发布、保留页及受限次数，便于辨认实际选页和预算差异。

### Voxy 原生模型、染色与上传

| Fabric 使用的上游接口 | 固定发布包源码与生命周期 |
| --- | --- |
| ModelFactory(Mapper,ModelStore)、ModelFactory.mapper、free() | client/core/model/ModelFactory.java:123–151,973–978。构造完注册当前 Mapper 的模型目录，释放时撤销。ModelBakerySubsystem.java:23–40,50–60 启动模型工作线程并在释放前等待线程结束。 |
| processModelResult() → processTextureBakeResult(...) | client/core/model/ModelFactory.java:225–252,295–298,396–457,634–702。先执行原生烘焙，再在上传队列接收结果前复制 64 B 描述符，保留原生六面数组引用、遮挡/光照 metadata 和 mip 参数。重复模型的返回为空并复用 getModelId(int) 的已有映射。getModelMetadataFromClientId(int) 提供 CPU 元数据，见同文件 :948–969。 |
| ModelBakeResultUpload.model/modelId/hasMips、MemoryBuffer.asByteBuffer/MemoryBuffer(long)/free()、MipGen.putTextures(...) | client/core/model/ModelFactory.java:347–393、common/util/MemoryBuffer.java:10–58,95–100、client/core/model/MipGen.java:76–124。原生结果保持原来的上传和释放顺序。桥接工作器按需重建 16、8、4、2 四级，以原生 RGBA 数据传输。TextureUtils.java:246–267 的 mip 运算会调用真实 Sodium 颜色工具。 |
| getTintSources(BlockState)、captureColourConstant(List,BlockState,Biome) | client/core/model/ModelFactory.java:429–455,639–667,790–862。桥接保留真正建立该唯一模型的状态和 tint source，以当前 Mapper 的 biome 键和官方同一计算输出颜色。Voxy 对未注册的 biome 名称取 plains，见 :307–315。Voxy 的局部 GPU LUT 偏移会随新增 biome 调整，见 :713–787。 |
| VoxyRenderSystem(…)、modelService、ModelBakerySubsystem.factory/requestBlockBake/shutdown | client/core/VoxyRenderSystem.java:59,84–173,542–553、client/core/model/ModelBakerySubsystem.java:16–26,50–60,63–82。原生 renderer 完整构造后开启主动需求入口，在原生 shutdown 开始前撤销。client/core/model/bakery/SoftwareModelTextureBakery.java:59–83 的 GL 图集初始化继续由原生 renderer 负责。 |
| ModelFactory.processUploads()、ResultUploader.upload(ModelStore) | client/core/model/ModelFactory.java:326–344,362–393,713–737。接管帧尾最多从原生队列取两个结果，复用原有上传和释放，并恢复 GL 像素状态。原生模式沿用原来的清队列行为。模型请求与待上传模型共享 8 个额度，含水模型可由上游为其流体额外排一次烘焙，新增 biome 的大块 LUT 上传大小仍由上游决定。 |

模型只在位 28 和 30 同时可用、Voxy 模型 owner 可用时发布。工厂代次变化后新开 epoch，旧页及原生 ID 不进入新代。对每个待发页先公布字典，再发模型、状态别名和群系色，最后发布原格式 Upsert。未烘焙的模型进入最多 128 个待处理页的队列，其余候选可以继续扫描。waitingModels 区分原生模型等待与数据缺页。每个模型槽最多 8 个模型，绑定和群系色槽最多 256 条。

verifyExternalLodVendor 传入 -PsodiumLodJar 后，追加实际 Voxy 和 Sodium JAR 的 CPU mip、群系颜色、快照生命周期及 SHM 类型 5/6/7 契约。隔离 Fabric Loader 类加载探针还核对工厂、原生 owner 和帧尾注入。实机切换、画质与 GPU 帧成本仍以真实世界录像验收。

## Distant Horizons 3.4.1

`core/` 和 `api/` 下引用来自官方 Core 提交 `5767db3484192d34fe9fb2424505d04ddc2b66ef`。表中的路径前缀分别为 `core/src/main/java/com/seibel/distanthorizons/core/` 与 `api/src/main/java/com/seibel/distanthorizons/api/`。Minecraft 包装器来自官方主仓库提交 `b2dd05e830b13a09b6d3b1a601ef93fd4f15be9d`，前缀 `common/src/main/java/com/seibel/distanthorizons/common/`。

| 引用 | 官方源码位置与用途 |
| --- | --- |
| `DhApi.Delayed.worldProxy`、`IDhApiWorldProxy.worldLoaded/getSinglePlayerLevel`、`IDhApiUnsafeWrapper.getWrappedMcObject` | API `DhApi.java:98–118`、`interfaces/world/IDhApiWorldProxy.java:30–37,67`、`interfaces/world/IDhApiLevelWrapper.java:42`、`interfaces/IDhApiUnsafeWrapper.java:49`。Core `world/DhApiWorldProxy.java:72,140–153` 的 `getSinglePlayerLevel` 在实际客户端提供包装器，包括远程客户端。只有原始 Minecraft Level 实例与当前场景相同才接入。 |
| `ILevelWrapper.getDhLevel`、`IDhLevel.getFullDataProvider` | Core `wrapperInterfaces/world/ILevelWrapper.java:50,103`、`level/IDhLevel.java:83`。远程实现见 `level/DhClientLevel.java:315`，本地实现见 `level/AbstractDhServerLevel.java:308`。主仓库 `wrappers/world/ClientLevelWrapper.java:229–231,569` 与 `wrappers/level/ServerKeyedClientLevelWrapper.java:11` 分别给出实际包装器与带服务端维度键的派生包装器。 |
| `FullDataSourceProviderV2.repo`、`FullDataSourceV2Repo.getTimestampsForRange`、`FullDataSourceProviderV2.getAsync` | Core `file/fullDatafile/V2/FullDataSourceProviderV2.java:98,174–239,507–519`、`sql/repo/FullDataSourceV2Repo.java:755–797`。在后台以原生层级和坐标限定 SQLite 索引，并通过提供器异步分配与加载 FullDataSource。提供器负责原生格式读取、压缩与错误处理。 |
| `addDataSourceUpdateListener`、`removeDataSourceUpdateListener`、`IDataSourceUpdateListenerFunc.OnDataSourceUpdated` | Core `file/fullDatafile/V2/FullDataSourceProviderV2.java:146–149`、`file/fullDatafile/IDataSourceUpdateListenerFunc.java:4–6`、`file/fullDatafile/V2/FullDataUpdaterV2.java:124–174,213–216`。通知发生在持久化更新之后。回调只合并 position，不向桥接线程转交回调所借用的池对象。 |
| `FullDataSourceV2.mapping`、`columnGenerationSteps`、`getColumnAtRelPos`、`getPos` | Core `dataObjects/fullData/sources/FullDataSourceV2.java:61–76,91–116,241–273,291–299,1285–1310,1315–1350,1374–1376`。原生 64² 柱以 X 为外轴存储，按下降 Y 排序。编码时保留全部垂直段并输出上升 Y，按 Z 为外轴发出 8² 页。Core `util/FullDataPointUtil.java:47–69,160–170` 给出 ID、垂直长度与最低 Y 及双光照的位布局。`pos/DhSectionPos.java:53,61–75,99–103,176–215` 与 `file/fullDatafile/V2/FullDataSourceProviderV2.java:74–95` 给出位置和细节范围。Core `util/objects/pooling/PhantomArrayList/AbstractPhantomArrayList.java:19,84` 负责将池借用归还。 |
| `FullDataPointIdMap.getMaxValidId/getBlockStateWrapper/getBiomeWrapper`、`IDhApiBlockStateWrapper.isAir`、`IBiomeWrapper.getSerialString` | Core `dataObjects/fullData/FullDataPointIdMap.java:97–99,118`、`wrapperInterfaces/world/IBiomeWrapper.java:32`。API `interfaces/block/IDhApiBlockStateWrapper.java:38`。主仓库 `wrappers/block/BlockStateWrapper.java:1685–1704` 返回完整 Minecraft BlockState 或原生 air，`wrappers/block/BiomeWrapper.java:99,222,242–309` 提供序列化群系键和 EMPTY 标记。`api/enums/worldGeneration/EDhApiWorldGenerationStep.java:51` 定义列的未生成状态。 |
| `RemoteFullDataSourceProvider`、`canQueueRetrievalNow(boolean)`、`isRetrievalAllowed`、`queuePositionForRetrieval(Long)` | Core `file/fullDatafile/RemoteFullDataSourceProvider.java:50,98–151`、`file/fullDatafile/GeneratedFullDataSourceProvider.java:58,124–181,246–333`、`file/fullDatafile/V2/FullDataSourceProviderV2.java:416–433`。加载已在本地的页时可自动同步服务器新版本，未知页沿上游共享远程队列排队。上游的去重、下载限流与距离校验见 `generation/queues/RemoteWorldRetrievalQueue.java:59–79,100–126`。远端下载、集成服务器生成和本地采集共享上述更新通知路径。 |
| `ClientApi.renderLodLayer`、`renderFadePass`、`LodRenderer.render/renderDeferred`、`IDhApiTestTriangleRenderer.render` | Core `api/internal/ClientApi.java:343–365,419,614–657,694–769`、`render/renderer/LodRenderer.java:109–126`、`render/RenderParam.java:29`、`wrapperInterfaces/minecraft/IProfilerWrapper.java:24`，API `interfaces/render/renderDef/IDhApiTestTriangleRenderer.java:35–37`、`methods/events/sharedParameterObjects/DhApiRenderParam.java:35`、`enums/config/EDhApiMcRenderingFadeMode.java:34`。包住实际绘制调用并保留前置任务和 profiler 生命周期。淡化入口独立受同一所有权控制，背景 quadtree 和同步仍由 Core `level/ClientLevelModule.java:89–129`、`level/DhClientLevel.java:230–250` 驱动。 |

### DH 近景接缝的分页顺序

桥接读取 `DhApi.Delayed.configs.graphics()` 的 `maxHorizontalResolution` 和 `horizontalQuality`。API 声明见 `DhApi.java:98–104`、`interfaces/config/IDhApiConfig.java:35`、`interfaces/config/client/IDhApiGraphicsConfig.java:81,87`、`interfaces/config/IDhApiConfigValue.java:40`。细节和距离参数见 API `enums/config/EDhApiMaxHorizontalResolution.java:40–68`、`enums/config/EDhApiHorizontalQuality.java:38–53`。Core `render/QuadTree/LodQuadTree.java:1295–1356` 将水平距离除以距离单位与区块宽度的乘积，再按画质的对数曲线选层。Core `pos/blockPos/DhBlockPos2D.java:74–75` 使用水平欧氏距离，`util/LodUtil.java:67` 定义每区块 16 格。`BLOCK + MEDIUM` 在 384 格处由 detail 0 进入 detail 1，在 768 格处进入 detail 2。

Fabric 先索引近景边界所需的原生层级，再扫描相邻较粗层与其余层。DB 和远端分别优先调度近边区段，并轮转其他层级。已有近边 DB 读在首次页发送前可获得至多 50 ms 的优先时间。冷缓存仍沿 DH 原生远端队列请求，DB 与远端继续使用最多四份本地读取和两份在途请求。近边区段内先发接缝附近的小页。明显较粗的区段先发离接缝更远的页，再补该区段的其余页。页内容、原生层级和移除索引保持一致。`VoxGlint DH first native page detail` 同时记录首个实发页和当时的目标细节，用来核对启动调度。

读取带也使用该画质快照。对 detail `d`，读取到原生曲线进入 `d+1` 之前的最后一格，保留已支持的近边读取带作为下限，并受当前请求半径限制。移动、脏键、远程请求和回收均使用该范围。现有 QA 的主世界缓存中，旧读取带在 256 区块范围内排除了 114,688 个有原生 detail 4 数据的区块。

Core `dataObjects/fullData/sources/FullDataSourceV2.java:1108–1149` 可能先将父层复制目标标为 `DOWN_SAMPLED`，再复制跨度。没有有效跨度的继承列保持缺失，可以由父层补足。有有效跨度的继承列仍保留原生数据。

### DH 顶部空气

Core `dataObjects/transformers/LodDataBuilder.java:128–130,152–159,234–255` 以最高合法方块的上一格初始化 AIR。主仓库 `wrappers/chunk/ChunkWrapper.java:296–311` 计算该高度。DH 按闭开区间编码后，AIR 终点会落在维度高度加一。

粗略地表生成器有第二个终点。主仓库 `wrappers/worldGeneration/DhRoughSurfaceGenerator.java:311–358,1050–1053` 将 AIR 延伸至 `getMaxHeight() - getMinHeight()`。主仓库 `wrappers/world/ServerLevelWrapper.java:296–307` 的前者是维度高度。主世界最低 Y 为 −64，故此 AIR 可延伸至相对 Y 448。Core `dataObjects/fullData/sources/FullDataSourceV2.java:730–768,802–920` 合并这两条路径的高度转折。Core `sql/dto/FullDataSourceV2DTO.java:457–469,598–645` 按原值重建高度和光照，`sql/repo/FullDataSourceV2Repo.java:265–266` 的 SQLite `MinY` 已废弃。

只读抽查本机远程客户端的 164 条 SQLite 行，在 section 14 页 0 复现 `[217,385)`、`minecraft:ocean`、AIR、天空光 15、方块光 0。LOD 7/8 还出现了同时保留 385 与 448 两个转折的列。Fabric 只会裁除这两个已知终点对应的原生越界空气。合法范围内的状态、群系、双光照、实块、水底和水层完整保留。原始段的顺序和重叠继续校验。未知空气终点、越界非空气和越界水会使该页无效，VLOD 通用边界保持不变。

DH 在 VoxGlint 接管后沿用两项原生渲染线程维护工作。Core `render/RenderParam.java:82–91`、`api/internal/SharedApi.java:165` 和 `world/IDhClientWorld.java:30` 确定当前客户端维度的装载入口。Core `world/DhClientWorld.java:103–141,162–201` 负责维度保活、服务端键申请以及已有区块补接，`api/internal/ClientPluginChannelApi.java:74–108` 处理服务端回应。Core `render/RenderThreadTaskHandler.java:128–195` 提供同一任务队列及时间预算。桥接状态下按 250 ms 检查维度，每帧以 250 µs 预算推进 DH 队列。上游单个任务可以超出这段预算，冷维度初次装载仍含上游数据库初始化。

DH Core `render/QuadTree/LodQuadTree.java:739–744,927–938,1131–1146` 从已能渲染的节点推进父子层级，并把待处理网格计入世界生成的背压。`render/QuadTree/QuadTreeTickNodeHolder.java:127–136` 从这些节点派生世界生成候选。接管期间保持原生上传、完成回调及缓冲回收，保障缺页生成、服务端同步和归还画面。

## 运行与诊断

- `/voxglint far` 的远景来源可设为自动、内置、Voxy 或 DH。设置键为 `minecraftue-clipmap.json` 的 `source`，值为 `auto`、`builtin`、`voxy`、`dh`。自动按 Voxy、DH、内置排序。选定的外部来源未就绪时使用内置。
- `/voxglint status` 或 `/voxglint perf 10` 的 `externalLod` 包含源、已提交源、epoch、记录、字节、背压、覆盖、DB 初始化、脏键读取、远端请求、首批发布和首批 UE 提交时延。`dbReads` 指由持久化索引命中的逻辑读取，原生缓存可满足其中一部分。Voxy `activeReads` 指仅从活跃区段发现的初始读取。
- `externalLod.dhReads` 按原生 detail 0–8 给出 `startedByDetail`、`leasedByDetail`、`publishedPagesByDetail`。分别统计已获读取 future 的区段请求（含重试）、通过有效性检查并开始编码的区段、已进入 SHM 的 Upsert 页。由此可以区分读取、编码和接收端的积压。读取位复用时，同类已完成读取按提交顺序取用。近景衔接优先及短暂的首批衔接等待仍照常执行。
- 启用 `/voxglint perf` 时，`voxglint.DhRenderMaintenance` 记录接管期间每次 DH 维护耗时，`voxglint.DhRenderTask` 记录原生队列项的名称和实际执行时间。单项探针拦在发布版 `core/render/RenderThreadTaskHandler.java:145–195` 的 `QueuedRunnable.run()` 调用上。原生循环在一个任务运行结束后检查软时间预算。
- `voxyIngest` 给出 UE 接管期间的 Voxy 冷区摄取提交数、原生任务完成数、待处理区块及光照等待。每列使用 section 位图合并区块、光照、方块和群系事件。客户端每 tick 受 250 微秒预算和最多六份区段快照约束，已开始的单份复制可以跨过时间预算。切回原生后清空仍由 Fabric 持有的请求，原生队列继续处理已经收到的不可变快照。
- 旧版本渲染器不会宣告能力位 28，只走现有内置链路。外部源的 GPU 提交确认到达后，Fabric 暂停集成服务器的内置远景预取。正在切换时和内置恢复后可继续预取。远程 Anvil 缓存保留，供快速切回内置地形。
- UE 接管后原有 `GameRendererMixin` 在 Minecraft 顶层跳过原生世界绘制，因此双 Mod 的细粒度调用计数可以是 0，同时 `nativeSuppressed` 为真。协议契约测试单独验证所有权门控。JAR 验证检查实际注入描述符与调用点。实机恢复仍以切换后显示出的 Minecraft 图像为准。
- 近景输出的水面四角、岸边接触、列水面高度以及外部满源水共用 `14/16`。上覆水仍填满内部格，流水仍保留原有高度分布。双方协商流体四角能力时，UE 使用 detail 0 的上沿和邻柱实心状态计算与近景相同的角高。粗层保留原生柱样本的水面高度。
- 近景和远景共用实际绘制的区段掩码。近景水顶点在交界边回到静态角高，向已加载区段内侧四格平滑恢复几何位移。两侧照常计算世界坐标 FFT 法线、斜率方差及水体光学。
- 外部源的严格录制按已提交远景布局中心评估圆形覆盖。录制前要求当前世代与同一渲染回执的覆盖，确认所请求半径内的已知高度、体积及最大体素尺寸。目标超过 256 区块时同时检查外环。录制期间固定远景网格和掩码版本。场景、发布或近景掩码变化会使该段录制失效。

### DH 严格模式入口

在 Minecraft 实例根目录的 `minecraftue-clipmap.json` 合并以下设置，再启动 Minecraft 与渲染器。示例请求 512 区块、最大体素 16 格，近景请求为 4 区块。

```json
{
  "enabled": true,
  "source": "dh",
  "radius": 512,
  "quality": "custom",
  "customDensityPercent": 100,
  "customMaxVoxelSize": 16,
  "requestedNearRd": 4,
  "executionPolicy": "StrictCaptureMode"
}
```

Fabric JVM 参数 `-Dminecraftue.clipmap.executionPolicy=StrictCaptureMode` 优先于 JSON 策略。画质预设或自定义项决定体素上限。UE 可以直接采用 Fabric 消息 46 的请求。使用 UE 启动参数覆盖意图时，给两端设置相同的模式、半径和最大体素尺寸。Minecraft 日志的 `VoxGlint DH strict source request` 记录生产端选择，UE 覆盖遥测记录实际提交结果。原生库或远端若缺精细层，录制仍须等待实际合规覆盖。

在 `fabric-bridge` 运行 Java 验收。首次运行需要联网缓存依赖时，去掉 `--offline`。二进制核对使用两个官方 JAR 的绝对路径。传入实际 Sodium JAR 后，验证额外执行 Voxy 原生模型的 mip 和群系色契约。

```powershell
$env:GRADLE_USER_HOME = Join-Path $env:USERPROFILE '.gradle'
.\gradlew.bat check --offline --console=plain
.\gradlew.bat verifyExternalLodVendor --offline --console=plain "-PvoxyLodJar=$VoxyJar" "-PdhLodJar=$DhJar"
.\gradlew.bat verifyExternalLodVendor --offline --console=plain "-PvoxyLodJar=$VoxyJar" "-PdhLodJar=$DhJar" "-PsodiumLodJar=$SodiumJar"
```
