# 特殊材质阶段：独立候选与运行链路研发

> 本文保留离线阶段的历史数据。当前开发版接入进展、运行边界和验证方法见[运行库说明](pbr-runtime.md)。

基于 PBR505，原运行库 SHA256 0f031985419d8210a583f1f60e445b0ab74ca83d078f9fcd10b998bbbf6619c4 保持不变。独立 `candidate/vanilla-special.pbr` 包含521张16×16真实静态模型面候选（VGP2，仅辅助图），另有独立 `candidate/animated-candidate.vgf` 3张动画贴图14个物理帧、32个序列项。总524/804特殊条目已完成离线候选；242项待对应渲染路径，38项调试/破坏覆盖与粒子专用不需要强行赋予物理材质。逐项清单 [pbr-special-progress.json](pbr-special-progress.json)；原版完整图集清单仍为505运行库基线。

静态候选分工：192植物、123镂空结构、43静态光学、110床/蛋/crafter等状态面、53灯光与信号状态（其中51项发光分类，2项状态分类）。可见二值 alpha 边缘不采样空像素，不把孔洞当凹槽；透明像素中性。光学候选保留 alpha 与原色，平面非金属，不捏造吸收/折射或 POM。状态配对保留原有逐状态发光逻辑，蜡烛和轨道 on/off 辅助图一致，铜灯泡不同亮灭共享结构；不会把实时灯光强度烘入六通道。动画VGF1对整张源图与mcmeta fingerprint，保留序列、真实持续时间与插值元数据，不打包原图。

静态候选 SHA256 b24577388ca01d7d1f55be3825e34e33fe566efe24fb933c87170ab059ea8f0e；动画候选 SHA256 a9b54e00713fcf56d4ccaf1480910dce0e2761bdc3c98b558013aa26d60b2f35。使用官方26.3客户端本地重烘焙：
```
python tools/bake_special_pbr.py input/client-26.3.jar
python tools/report_special_pbr.py
python tools/test_special_pbr_library.py
python tools/test_pbr_animation.py
```

**验收边界**：候选不在生产 vanilla.pbr；静态特殊材质仍需 alpha-aware mip/原版 layer/两面/染色/风动/折射/发光与状态动态路径逐类验证。VGF1 目前无生产消费者，不能宣称动画材质运行。保留原有505运行库和独立候选资源，不以简单替换把数目变成实际覆盖率。

远端将相同静态候选以三份 VGP1 独立分片交付（175 / 175 / 171 条），避免大单文件传输限制。运行 `python tools/join_special_pbr.py` 重建上述字节完全一致的 VGP2 候选；脚本验证记录无重复和完整文件 SHA256。分片依旧不可代替生产库。


## Stage 2: 专用材质进一步覆盖

在保留第一阶段候选的基础上，新增106张16px静态特殊材质、55张尺寸保持的 DYN1 材质以及28张动画（180物理帧）。总计804张特殊纹理现有 627 静态辅助候选、55 尺寸保持/实体辅助候选、31 动画候选（194物理帧），64 为非物理粒子/透明发光覆盖或模型占位，剩27待专用路径验证。完整逐条记录 [pbr-special-progress-stage2.json](pbr-special-progress-stage2.json)。

- [101张静态增量](../candidate/vanilla-special-delta.pbr) 与 [5张实体相关静态面](../candidate/special-entity-static.pbr)：各自独立、指纹检测，旧521条未改。
- 原始尺寸 DYN1： [告示牌/木架等45张](../candidate/native-special-wood.dyn)、[干燥恶魂4张](../candidate/native-special-ghast.dyn)、[实体6张](../candidate/native-special-final.dyn)，包含实际模型 UV 和维度，尚不代表动态实体渲染可使用。
- [28张动画增量](../candidate/animated-more-candidate.vgf)：命令方块、灯笼、熔炉、植物等，实际物理帧和播放序列；保留既有 live emission。火焰、流体、传送门、部分幽匿感应与发光特效需专用实现。
- 64项无需物理 PBR 的语义数据仍保留，例如17色潜影盒的粒子占位图，真实实体皮肤不在原方块图集内。没有把它们算成生成材质。

仍待27项的组包括水/岩浆及传送门、火焰、幽匿动态全组/重生锚顶部、切石机锯、导管风效、未解析铃面及特殊硫方块。既有专用路径仍有效，但本轮没有做它们的实机验证或重新实现；不会用普通法线和粗糙度覆盖它们。505张运行辅助库不变，所有特殊候选继续独立隔离。

## 图集 / POM

[独立辅助图集 A1](pbr-aux-atlas-a1.md) 已完成纯CPU布局/UV导数/mip行候选与精确素材离线分析。原色不需要随辅助图放大；全量64px辅助地图仍可能跨幂次阈值，必须针对不同表面分级或去重后实测。尚未连接 Fabric/UE 真实纹理分配。

Fabric POM 可选 sender 以默认关闭的 JVM 属性 `minecraftue.experimentalTerrainHeight` 控制，并要求 peer 支持未宣告 bit37、边界 capability、已验证 shared cache base key、scene ack 和空闲 FIFO。候选不进入基础场景 ready 门槛；最大32MiB R8、后台2包队列保留 backpressure。UE 已写独立 R8纹理/eligibility adapter 和已验证 base key 解码；实际 UE dispatch/材质图未启用，既有湿润/折射链路必须做真实 shader 编译和一致UV验证。见 [UE适配器](pom-ue-adapter.md)。

离线 Java、C++、Python契约独立通过，完整 Fabric Gradle、UE 编译和实机显示/性能均未验收。


## Stage 3: 最终逐项收官审计

最新 **724 张特殊材质候选**（628 静态、55 原始尺寸、41 动画，合计305物理帧），64 非物理用途，2 无模型/粒子引用的旧铃面，5 已有水/岩浆专用路径经源码确认，最后9项仍需专用实机链路验收或开发。纹理计数不等于独立方块种类；原版方块图集804项守恒。见 [最终逐项清单](pbr-special-progress-final.json)。

本轮增加 potent_sulfur 的普通固体矿物响应（特殊 geyser/粒子语义不烘入材质）以及10项幽匿、重生锚顶部和锯片动画辅助候选；[动画独立包](../candidate/animated-final-candidate.vgf)。水/岩浆的既有专用路由不应被普通 PBR 替换；火焰6项、下界门1项当前仅有语义发光/普通动画链路证据，导管风效2项捕获路径仍未确认。这些特殊效果仍需逐项实机核验。
