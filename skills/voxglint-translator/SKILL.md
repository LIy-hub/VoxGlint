---
name: voxglint-translator
description: Build and verify optional Fabric translators for VoxGlint API v1 when a mod needs custom rigid meshes, attachments, moving lights, or CPU-authored dynamic textures.
---

# VoxGlint 翻译器

## 1. 分诊

确认目标 Mod、精确版本、实体或方块实体注册 ID、触发条件和可重复场景。需要替换原版动态网格时使用 Claim。为原版对象追加模型或灯光时使用 `PartHook`，并按 `Context.kind()`、`typeId()` 过滤。没有单个来源对象的效果用世界翻译器。可见世界层由相机距离和动态配额约束。

## 2. 调查

从目标 Mod 源码或开发环境确认状态、材质、模型、光源位置和更新节奏。回调中的 `Context.source()` 是目标原生对象，仅在当前回调中读取。用目标 Mod 的类型做安全检查，或在集成源集中把对象转换为小型状态快照。方块实体的 `x/y/z` 是方块的整数下角坐标，实体位置已经过局部 tick 插值。

## 3. 脚手架

将 `fabric-bridge/build/libs/voxglint-0.31.0-api.jar` 放入集成项目的 `libs/`，使用 JDK 25。依赖路径可以替换为对应发行版本。

```groovy
java {
    toolchain.languageVersion = JavaLanguageVersion.of(25)
}
dependencies {
    compileOnly files('libs/voxglint-0.31.0-api.jar')
}
```

在客户端 Mod 的 `fabric.mod.json` 合并以下字段。让 Fabric 通过专用 entrypoint 加载集成类。常规客户端入口保持独立，确保未安装 VoxGlint 时目标 Mod 仍能加载。

```json
{
  "entrypoints": {
    "voxglint": ["example.voxglint.CogwheelMachineTranslator"]
  },
  "suggests": {
    "minecraft_ue_bridge": "*"
  }
}
```

| 类型 | 用途 |
|---|---|
| `VoxGlintApi` | API 版本、entrypoint 名称和协商能力 |
| `ApiRange` | 闭区间版本兼容声明 |
| `VoxGlintTranslator` | 集成入口与唯一 ID |
| `VoxGlintRegistrar` | 注册 Claim、世界翻译器和挂件 |
| `Translator` | 单次采样、世界重置、上下文与帧输出 |
| `PartHook` | 为可见来源对象附加输出 |
| `Channel` | 持有、创建和释放模型、刚体骨架及纹理 |
| `Visibility` | 可见、可见且无阴影、隐藏 |
| `Material` | 纹理来源、混合、发光、阴影、文字与排序 |
| `Mesh` | 三角形或四边形顶点及法线构造 |
| `Model` | 网格与材质的可复用句柄 |
| `RigidRig` | 命名子部件及其模型 |
| `RigInstance` | 世界根位姿与局部子部件位姿 |
| `Light` | 点光或聚光，使用世界坐标 |
| `DynamicTexture` | CPU 侧 BGRA 存储和 ARGB 矩形写入 |

## 4. 实现

- 在 `register` 中创建可复用模型和材质。每次回调提交完整的可见实例与灯光列表，复用静态网格句柄。刚体网格局部坐标以格为单位，使用 Minecraft 右手系（+X 向东、+Y 向上、+Z 向南）。按外向绕序定义面。四元数按 `x,y,z,w` 排列并归一化，根变换乘子部件局部变换，自身缩放为正的均匀缩放。
- 同一回调内用稳定且非零的局部实例和灯 ID。重复的实例 ID、跨 Channel 句柄与非法位姿会触发回调失败。成功的空 Claim 表示隐藏原版网格。优先级高者先执行，同优先级按 ID 升序。世界切换时通过 `onWorldReset` 清理缓存或释放世界资源。
- 使用 `Light.shadedLamp` 配合灯罩的 `Visibility.NO_SHADOW` 或 `Material.castShadow = false`，保留光照和场景中其他物体的阴影。同一回调中，包住光源的紧凑模型默认也关闭投影。需要保留投影时传入 `FrameOutput.model` 的 `forceShadow` 参数，并保持材质投影开启。Spot 方向用有符号字节分量，锥角用半角度数，体积散射比例使用 Q8.8。
- 保留同一个 `DynamicTexture` 句柄，向实际变化的区域写入最小的 ARGB 矩形。像素排列从左上角起逐行紧密存放。大范围修改会合并为整图并切片传输。线程可以写入这些矩形，模型、灯光和位姿仍在采样回调中提交。
- 使用 `channel.capabilities()` 获取当前灯光、纹理及世界动态限制。需要兼容旧渲染器时，为 API 灯光提供合适的发光材质并控制实例缩放。

参考样例同时演示旋转齿轮、灯罩、显示面板和点光。它使用示例方块实体 ID 与独立的演示时钟，接入真实机器时应读取该机器的状态与同步时间。[CogwheelMachineTranslator.java](examples/CogwheelMachineTranslator.java)

### 双层材质与提交边界

使用本仓库构建的 v1 API JAR 和包含扩展的 Fabric 宿主。既有单层翻译器保持原有接口。调用新方法的集成需要对应版本的宿主，在缺少这些方法的旧模组上仅声明 `ApiRange.exact(1)` 不足以保证加载。

通过 `Channel.createLayeredModel(mesh, base, additiveTexture)` 创建共享网格的底材和加法发光层。两个绘制通道共用位姿、UV、顶点颜色与透明度。加法层采用无光照材质，关闭投影，使用独立纹理。让不发光区域的颜色和 Alpha 都为零，底材的透明区域需要在加法纹理中自行遮罩。透明底材可选排序层 0–2，下一层留给发光。一个四边形占两个实例、八个顶点。该效果不自动产生点光。

在采样时检查 `channel.supportsAdditiveLayers()`，渲染器切换后该值可能变化。示例 [BarrelIndicatorTranslator.java](examples/BarrelIndicatorTranslator.java) 使用原版木桶、两张运行时生成的贴图和一个四边形。将入口配置为 `example.voxglint.BarrelIndicatorTranslator`，在空旷处放置木桶并从上方观察。支持扩展时，深灰板上应显示琥珀色加号。示例在旧渲染器上主动选择单层深灰板。

一次 Claim、一个 PartHook 或一个世界翻译器构成独立的提交组。支持发光层和 API 灯的渲染器会一起为该组核算几何、纹理和依赖灯预算。纹理尚未就绪或预算不足时，整个组延期，并尝试原版动态捕获。旧端缺少可选发光层或 API 灯时，保留可用底材，纯灯 Claim 则需要灯能力及空余灯槽。成功的空 Claim 仍表示明确隐藏。独立光源可用单独的纯灯 PartHook，使用独立选灯预算。`/voxglint translators` 的 `captureOutcomes` 按翻译器统计结果，`/voxglint missed 10` 和 `/voxglint inspect` 可继续定位失败原因和实例。

可放置机器与木桶的独立测试模组使用同一套 API。构建、故障注入和期望对象清单见 [Translator v1 兼容验收](../../docs/translator-v1-compat.zh-CN.md)。

## 5. 验证

1. 用 JDK 25 和 API JAR 单独编译集成类。运行仓库的 `verifyApiContract`、`verifyTranslatorHost` 和 `verifyProtocolParity`。
2. 在实际目标版本中启用 VoxGlint 渲染。提供 `/voxglint` 命令的版本可通过命令补全确认当前入口。进场后从多个角度检查坐标、齿轮转轴、灯罩颜色与阴影、纹理局部更新，以及退出、切维度后的清理。
3. Wave 6 提供翻译器命令时，运行 `/voxglint translators` 查看状态、实例数、灯数、EMA、峰值与退避时间。Wave 5 可从宿主诊断读取同一数据。验证高优先级回调出错后低优先级或原版恢复，并验证下次重试能重新获得 Claim。
4. 关闭或移除 VoxGlint 后重复进入场景，检查 Mod 的常规渲染路径。视觉通过需要实际客户端和 UE 的运行证据。
