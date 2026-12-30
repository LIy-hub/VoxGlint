# A0 · 可选内置 PBR tile 预拼接预算

候选代码；尚未实机或完整 Fabric 构建。用户可通过 JVM `-Dvoxglint.pbrAtlasBudgetMiB=128` 选择逻辑三张 RGBA8 mip 图集预算（MiB，0 禁止可选 promotion，最大 4096；无效输入回退 128）。该值不是总 GPU 显存上限；原版/资源包自身必需图集即使超过预算仍交给原生 loader，不会被 A0 强行降质。GL 设备实际纹理上限和 BridgeWire.MAX_ATLAS_EDGE 同时限制可选扩展。GPU/CPU 临时峰值、查找表、其他资源未计入，不能声称实测显存。

- 修改原始共用 TerrainMipMixin（stitch HEAD）：读取 SpriteLoader.maxSupportedTextureSize，传给 TerrainMipAlignment 三参入口。26.2 / 26.3 / 26.4.1 的官方未混淆 JAR 经 javap 核对，均有该字段、Stitcher(int,int,int,int)、Entry(width,height,name)、Options.textureFiltering/maxAnisotropyBit。26.3 字节码直接验证实际先计算 effective mip、再用 anisotropy bits 创建 Stitcher。这是 API/字节码证据，不是 Mixin apply 验证。
- 通用 planner 先 probe 不含 promotion 的候选图集，再尝试全部匹配项；超过限制，则用按优先级、资源名排序的确定性前缀二分，只采纳原生明确接受的集合，最多 20 次 dry-run（非单调空间不保证最优）。三图 mip bytes 精确使用理论像素尺寸，每像素 12 bytes；捕获明确 StitcherException 作为容量拒绝，其它异常传播，不假装通过。额外日志输出 baseline/admitted W/H/mip、源 cap、理论 bytes、配置预算、候选/准入数量、probe次数。
- 现代原生 dry-run 使用尺寸记录（无 NativeImage 分配）；选定 64px 的 16px sprite 才做像素精确复制。旧 505 候选中仅 grass_block_side_overlay/oak_leaves/ice 有透明/半透像素，仍保留旧准入行为，之后新 non-opaque 默认不 promotion（待 alpha mip 资格验证）。不修改其他原始高分辨率 pack 纹理，外部 LabPBR sidecar 保持优先。Sidecar alignment 先执行，probe 使用最终矩形；若该基础拼接明确失败，丢弃可选 sidecar resize、保留原输入；预算只是限制 PBR promotion，非强制更改原 pack。
- legacy 1.20.1 / 1.21.1 官方 mappings + 字节码确认 maxSupportedTextureSize 字段存在，但其 Stitcher(int,int,int) 使用 requested mip，最终尺寸还有 minWidth/minHeight 动态约束，所以不启用未经资格验证的 A0 probe；生产路径明确记录 legacy no-budget 并保持旧行为，不宣称这两个版本已受新预算保护。
- 本阶段不修改 bridge wire、POM、UE shader、PBR material records，不改变已有已入选 tile 的质量。预算缩减时未获 64px 的材质仍由已有辅助图 area filter 使用对应 16px sprite；细微凹凸的降质仅发生在预算回收的材质。
- 当前纯 JDK 21 的 javac `-source 17 -target 17` 与 AtlasPromotionBudgetContract 已通过；系统缺少完整 JDK17 ct.sym，尚不是 Java17 API 编译确认。合同测试覆盖不改高分辨率 pack、确定性原生拒绝下优先级、源硬上限、预算禁用/越限、baseline拒绝、未知 probe异常不被吞掉、5 mip bytes和配置解析。
- TODO：正式 Gradle check 运行契约；MC 26.2/26.3/26.4.1 实际启动，核对日志中 admitted layout 与实际 stitch layout、Options reload 稳定性、原图 UV、匹配像素和 sidecar 资源所有权；若实际 layout 受其他 mod 注入影响，应在实际 Stitcher 工程调用点防护或报告而非绕过。测试 505/扩展集与 vanilla、高清资源包、超大 pack、GL/Metal/DX12设备限制、帧时/reload 峰值。legacy native adapter验证完成后另行启用。纯 JDK fixture 不是图集实机验证。
