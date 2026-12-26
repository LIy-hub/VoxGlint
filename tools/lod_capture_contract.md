# VoxGlint LOD P0 拍摄接入

现有 `-BridgeShotConfig` 中的 `RequireClipmap=1` 会启用严格拍摄预检。开拍后，UE 将当前布局锁定到各 pass 结束，并记录机器可读的帧区间。预检失败或镜头中途变更时，渲染器写入 `INVALID.txt` 后退出。每个镜头使用独立的输出目录。

## 参数

- 从实例的 `minecraftue-clipmap.json` 选择 `radius`、`quality`、`requestedNearRd` 和 `executionPolicy`。例如 `radius=96` 对应请求半径 96 区块，`quality="ultra"` 对应 `200/4`。严格模式必须在实例 JSON、Fabric JVM 或 UE 命令行显式声明请求视距。Fabric 在原版应用启动图形预设后，将合法范围内的显式请求一次性应用到客户端视距选项。`-Dminecraftue.clipmap.requestedNearRd=32` 优先于实例 JSON。集成服务器按原版流程读取此选项并通告实际半径，运行中仍可用原版选项调整实际视距。
- 可在 UE 侧显式传入 `-ClipmapPolicy=StrictCapture -ClipmapRequestedNearRd=32 -ClipmapRadius=96 -ClipmapRequestedDensity=200 -ClipmapRequestedMaxVoxel=4`。Fabric 当前真实视距会独立上报。
- `r.VoxGlint.Clipmap.Backend` 用于 A/B，`0` 为 Legacy，`1` 为默认的 PackedArena。也可启动时传入 `-ClipmapBackend=0` 或 `-ClipmapBackend=1`。严格拍摄锁定后保持已提交的后端。
- `r.VoxGlint.Clipmap.PyramidCache` 独立选择存档读取方式，`0` 为原 MCA 读取器，`1` 为默认的磁盘体素金字塔。启动参数为 `-ClipmapPyramidCache=0|1`。`-ClipmapPyramidDir=<目录>` 可指定金字塔根目录，默认使用 `Saved/ClipmapPyramid`。严格拍摄锁定期间推迟切换。
- `-ClipmapMemoryBudgetMiB` 设置布局预算，默认 256 MiB。`-ClipmapBufferLimitMiB` 是同一参数的别名。`-ClipmapTileCap` 的默认值是 28,000，可显式设为 1–65,536。Legacy 分别对 CPU 工作缓冲、常驻加待提交 GPU 几何使用同一预算，上限计候选瓦片。PackedArena 对设备本地缓冲预留和分配使用预算，上限计实际非空子砖，CPU 工作缓冲单独记录。Voxy 和 DH 的原生 Arena 使用同一个启动预算。
- `-ClipmapTelemetryDir=<镜头目录>` 指定日志目录。默认是 UE 的 `Saved/LodTelemetry/<RunId>`。状态文件约每秒刷新，在状态变化、布局提交及录帧时也会更新。
- `LodPreflightTimeoutSeconds` 是 `BridgeShotConfig` 的开拍总等待时间，默认 180 秒。预检以至少相隔 0.5 秒的近景状态确认视距已稳定。服务端刚进世界时通告的临时半径也会进入遥测。预算或源数据失败会提前中止。拍摄期间发生回退会立即判废。

## 外部批处理

同一镜头的 UE 渲染、原始帧和遥测使用独立目录。以 `RequireClipmap=1` 启动 UE 后，批处理可同时轮询预检状态。在视频编码或发布前，用 `postflight` 验证每个 pass，例如 `clean`。

```powershell
python tools/lod_capture_contract.py preflight --status "$shot/lod_status.json" --near-rd 32 --radius 96 --density 200 --max-voxel 4 --timeout 180 --report "$shot/preflight.json"
python tools/lod_capture_contract.py postflight --telemetry "$shot/lod_telemetry.jsonl" --capture-name clean --expected-frames 300 --report "$shot/postflight-clean.json"
```

命令退出码 0 表示 `READY` 或 `VALID`，2 表示 `INVALID`。同一运行内 pass 名重复时，用对应 `CaptureBegin` 的 `CaptureId` 选取。`postflight` 检查整个区间的连续序号、世界和布局代次、配置修订、每次回退、逐帧锁定状态及帧数。光有视频文件或 `DONE.txt` 不足以证明镜头有效。

自行驱动取帧的程序可传 `-ClipmapPolicy=StrictCapture -ClipmapLockLayout -ClipmapCaptureEveryFrame`，预检追加 `--wait-for-lock --ticket <ticket.json>`，采集结束后读取最新 `lod_status.json` 的 `Sequence`，以 `postflight --ticket <ticket.json> --end-sequence <该值>` 验证。这个流程的帧数对应 UE 的连续世界帧观测。内置 `BridgeShotCapture` 为实际保存的帧单独写入 `CaptureFrame` 和镜头内帧号 `ShotFrame`。

Voxy 和 DH 的预检及录制后验证使用实际渲染回执。验证检查内外圆的精确列数、完整高度和最大体素尺寸，并在整个录制区间核对同一份原生发布和近景掩码。内置 Clipmap 继续验证提交的密度与体素质量字段。

## 状态定义

- 近景以 Fabric 玩家所在区块为中心，按 Minecraft 26.2 `ChunkTrackingView.isInViewDistance` 计算 `RequiredNearColumns`。UE 只计入范围内已提交至少一个非空地形区段的列。`rd=16` 要求 921 列，`rd=32` 要求 3461 列。全空地形列不会增加已绘制数。严格镜头的相机必须落在已验证的近景范围和已锁定布局范围内。
- `FallbackFlags` 的第 0–5 位对应 `ClientViewMismatch`、`MemoryBudgetExceeded`、`TileCapExceeded`、`SourceDataMissing`、`WorldEpochMismatch`、`PlatformUnsupported`。其中 `SourceDataMissing` 包括请求布局内未保存的数据、无法打开的源及跳过的不可读块。覆盖仍在同步、画质字段不匹配和源状态心跳过期等情形由 `BlockReason` 表示。
- `LayoutEpoch` 随本次 UE 运行内的布局提交递增。`WorldEpoch` 复用 Fabric 的世界序号。`ContractRevision`、`SettingsRevision` 会记录配置变动，即使之后改回。`BuildHash` 是实际运行的 Viewer、Clipmap 与 Anvil 模块二进制指纹。单体构建使用运行中的可执行文件。`FrameIndex` 是 UE 进程内帧号。
- `FirstCommitSeconds` 从 UE 接收当前世界到第一次布局提交。`StagingMemoryBytes` 是 CPU 布局构建峰值，包含工作区和网格结果。`Clipmap CPU staging` 日志还记录工作区和结果缓冲的独立峰值、最终结果字节及同刻分项。`GpuMemoryBytes` 是已提交几何的有效载荷，Legacy 计顶点和索引，PackedArena 计 8 字节面片和子砖元数据。`VisibleTileCount` 仍计已提交且未被近列完全遮盖的瓦片。`CacheHitRate` 按成功的本地 MCA 解析与缓存命中计数计算。
- PackedArena 追加 `GpuArenaUsedBytes`（含页对齐、共享索引和 LUT，以及提交或退休中的分配）、`GpuArenaReservedBytes`（设备本地缓冲预留）、`GpuArenaFragmentation`（1 − 最大可用连续区间 / 可用总字节）和 `GpuStagingReservedBytes`、`GpuStagingPeakInFlightBytes`（12 MiB 上传堆的总容量和实际排队峰值）。`PackedSubBrickCount`、`PackedQuadCount` 是已提交数量，`VisibleSubBrickCount`、`VisibleQuadCount` 来自最近主视图的近列遮罩、子砖视锥裁剪和 UE HZB。每环最多 384 个固定空间簇接受遮挡查询。`HzbCulledTileCount` 记录通过视锥和近列测试、随后随各自空间簇被遮挡剔除的瓦片。`ClipmapRingProxyCount` 记录已提交的环代理数量。
- Voxy 和 DH 的 `ExternalLod.ArenaBudgetBytes` 记录原生渲染器收到的预算。`ArenaReservedBytes` 和 `ArenaBytes` 分别记录已预留与已使用的字节，均计入独立的待提交 Arena。源切换期间两个 Arena 可共存。`RawPageBudgetBytes` 和 `PageStoreByDetail` 记录独立的 CPU 原始页预算及各层实占。
- 金字塔模式按已读取的有效列统计 `CacheHitRate`，以 `McaDecompressions` 另计实际解压。统计包含区域冷热、砖块读写和分段耗时。`bPackedLayoutCacheHit` 表示复用了校验过存档头表及区域代次的 PackedArena 派生缓存。仍以世界接收至 GPU 上传并提交完整布局的时间计算热恢复的 `FirstCommitSeconds`。
- 已刷盘的同代地形更新可触发 PackedArena 局部上传，`CommittedLocalRefreshes` 和 `LastRefreshUploadBytes` 记录实绩。严格模式在已提交布局内发现待应用的存盘修改时报告 `SavedTerrainPending`。拍摄锁内保持已提交布局和近列遮罩规则。

### Incremental pyramid streaming

The Anvil pyramid with the PackedArena backend uses incremental streaming by default. Set
`r.VoxGlint.Clipmap.IncrementalStreaming` or start UE with `-ClipmapIncrementalStreaming=0` to
run the complete-layout path with the same quality. The existing backend and pyramid-storage
switches remain independent. A strict layout lock defers streaming-mode changes.

The incremental path validates each cached mesh tile against the geometry and skylight
of its own brick and the bricks sampled by its faces and seams. Region cache format 2
preserves explicit Anvil air skylight. Earlier region caches rebuild on demand. For
an A/B run with independent storage, supply a separate `-ClipmapPyramidDir`.

`FirstCommitSeconds` measures the first usable incremental far draw. `CoarseCompleteSeconds`
measures completion of the startup coarse pages. `CoverageT95Seconds` measures when the
requested quality covers 95 percent of the source columns available in the requested
square. Missing or unreadable columns are accounted separately and continue to fail
strict preflight. `FullCoverageSeconds` records the final layout commit. The legacy
numeric memory fields remain available alongside the current and peak staging fields
and the arena allocation, capacity, and fragmentation fields.
