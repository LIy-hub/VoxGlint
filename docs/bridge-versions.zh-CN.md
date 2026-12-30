# Fabric 桥的版本选择与迁移

默认目标由 [gradle.properties](../fabric-bridge/gradle.properties) 的 `minecraft_version` 指定。当前默认 26.3，旧目标 26.2 继续使用原有构建目录和开发实例。[26.4.1 官方热修版](https://www.minecraft.net/en-us/article/minecraft-java-edition-26-4-1) 单独构建，最低 Fabric Loader 为 0.20.1。26.2、26.3 仍可用 0.19.5。这三个目标使用 JDK 25。Fabric 1.20.1 使用 JDK 17，1.21.1 使用 JDK 21，两者最低均为 Loader 0.16.14。所有目标均使用协议 v30。

## 构建和运行

用 JDK 25 运行 Gradle，构建 1.20.1 和 1.21.1 时还需分别安装 JDK 17 和 JDK 21 供工具链选择。从仓库根目录进入 `fabric-bridge` 后执行。PowerShell 下带小数点的 Gradle 参数需整体加引号。首次构建需要获取对应客户端和依赖，缓存齐全后可加 `--offline`。

```powershell
.\gradlew.bat build
.\gradlew.bat "-Pminecraft_version=1.20.1" build apiJar verifyNativeWeatherWorld
.\gradlew.bat "-Pminecraft_version=1.21.1" build apiJar verifyNativeWeatherWorld
# 可选，安装 JDK 17 后用它执行六项无游戏依赖的检查
.\gradlew.bat "-Pminecraft_version=1.21.1" "-PbridgeCoreJava=17" verifySharedBridge
.\gradlew.bat "-Pminecraft_version=26.2" build
.\gradlew.bat "-Pminecraft_version=26.4.1" build apiJar verifyNativeWeatherWorld
.\gradlew.bat "-Pminecraft_version=all" verifyMinecraftTarget
.\gradlew.bat "-Pminecraft_version=all" build apiJar verifyNativeWeatherWorld
```

| 目标 | 主 JAR | Loom 游戏目录 |
| --- | --- | --- |
| 26.4.1 | `build-mc26.4.1/libs/voxglint-mc26.4.1-0.33.0.jar` | `run-mc26.4.1` |
| 26.3 | `build-mc26.3/libs/voxglint-mc26.3-0.33.0.jar` | `run-mc26.3` |
| 26.2 | `build/libs/voxglint-0.33.0.jar` | `run` |
| 1.21.1 | `build-mc1.21.1/libs/voxglint-mc1.21.1-0.33.0.jar` | `run-mc1.21.1` |
| 1.20.1 | `build-mc1.20.1/libs/voxglint-mc1.20.1-0.33.0.jar` | `run-mc1.20.1` |

### 五个游戏版本共用一份渲染器

五个版本可以共用支持 26.4.1 新版存档调色板的 VoxGlint 0.33.0 Windows x64 渲染器。修复图集串色需要同时更新桥接 JAR 与 UE。早期 0.31.1 渲染器同样使用协议 v30，但可能缺少贴图边界协商。解压一次，在各实例的 JVM 参数中填入相同的 `-Dminecraftue.renderer.directory="D:\VoxGlint\minecraftue-renderer"`。目录下应直接包含 `Engine` 和 `MinecraftUEViewer`。共享的是磁盘上的程序和资产，每个游戏进程独立启动 UE。不要混用实例的 `mods`、配置、缓存或存档。内置安装器默认按实例安装，手工指定目录时自行核对清单和版本。

每个目标均支持 `-PbridgeRendererManifestSha256`。发布配对版本时先由 `tools/release/package_renderer.py` 打包共享渲染器，再将报告中的 `manifestSha256` 传给全部构建目标。这样五个实例的离线安装程序都会拒绝清单不同的旧包。手动目录和显式共享目录也会校验清单版本、协议、绑定的清单摘要和文件大小。只有未绑定摘要的开发 JAR 可以通过显式路径使用没有清单的本机 UAT 输出，此时日志会提示无法核对版本。

贴图边界使用 [v30 可选扩展](../protocol/README.md#地形贴图边界)。Fabric 按实际导出尺寸发送每张贴图的外框，UE 在采样底色、法线和材质时共用同一张边界表。检查实机日志时，Fabric 的 `atlas sprite bounds sent` 表明新能力已协商，进入世界后检查实例中的 `minecraftue-quality.txt.effective`，其中 `TerrainBoundSprites` 大于零表示 UE 已将贴图边界绑定到地形材质。`TerrainFilter`、`TerrainAF`、`TerrainMips` 分别记录实际应用的过滤方式、各向异性倍率和 mip 总层数。开发构建的 `Terrain sprite isolation` 还会记录查找表尺寸。原有图集缓存无需删除。改变地形材质输入时须重建并提交对应的七个材质资源。可分别在进程环境中设 `MCUE_NON_WATER_TERRAIN_ONLY=1` 或 `MCUE_WATER_P3_ONLY=surface` 运行 `Scripts/create_mc_materials.py`。

主 JAR 的 `fabric.mod.json` 精确声明游戏版本。每个实例只安装对应的一份主 JAR。1.20.1 和 1.21.1 走 Mojang 开发映射和 Loom 的 `remapJar`，生产环境使用 intermediary。不要拿 `-dev`、`-api` 或 `-translator-fixture` 包当主 Mod。26.x 保持官方命名空间。开发时从项目根目录运行 `.\Start-Bridge.ps1 -MinecraftVersion 1.20.1`，也可传入表内其他版本。测试旧世界先复制存档，避免新版写回。

发布脚本 `tools/release/Invoke-ReleaseBuild.ps1` 一次处理一个目标。传入对应的 `-MinecraftVersion` 和 `-MinecraftProfile`，给不同目标分配不同的工作目录和输出目录。验收 1.20.1 时可加 `-MinecraftJava "D:\Path To\jdk-17\bin\java.exe"`，1.21.1 可加 `-MinecraftJava "D:\Path To\jdk-21\bin\java.exe"`。脚本从客户端 JAR 读取游戏版本和数据包格式，在存档副本中测试主世界远景、切维度、退出、断线恢复和标题页。1.20.1 和 1.21.1 没有新版的末地自然闪光，测试数据包在末地召唤闪电，单独记录 `lightningBursts`。26.x 仍检查自然闪光。

启动验收从实际 Fabric 实例读取原生库目录、栈配置和必要的模块导出。1.20.1 的 Java 17 和 1.21.1 的 Java 21 不接受新版 Unsafe 参数。26.3 的客户端要求 `-XX:StackShadowPages=32` 和 `--add-exports java.base/jdk.internal.misc=ALL-UNNAMED`。Loom 已经传递栈配置，开发实例使用目标的 `bridge_jvm_export` 补齐导出。升级游戏时核对客户端的 `arguments.jvm` 和实际 `runClient` 参数。

1.20.1、1.21.1 与 26.2 退出验收要求服务端在关闭阶段明确报告所有维度已保存。26.3 移除了这条汇总日志，测试改为逐项检查三个原版维度的保存记录，并确认存档副本 `level.dat` 的 `LastPlayed` 已在关闭请求发出后更新。仓库根目录可运行 `python -B -m unittest discover -s tools -p "test_*.py"` 检查验收脚本。

## 26.4.1 热修版

用 `.\Start-Bridge.ps1 -MinecraftVersion 26.4.1` 启动独立实例。这个目标只声明 26.4.1。`targets/26.4.1/gradle.properties` 设置 `bridge_base=mc26.3`，按相对路径覆盖变动的 Java 类。资源和必需的 Mixin 清单由热修版单独提供。Gradle 9.8.0 和 Loom 1.19.7 通过仓库内的 Wrapper 和插件版本选择。

`verifySectionLayout` 从原版区段构造器生成方块和流体面，排序后检查实例、共享面、角点光照和传给 UE 的位置及 UV。26.4.1 已直接提供逐方块群系。多人缓存及单人 Anvil 读取都按每个 4×4×4 单元的中心采样，保留原有协议。单人存档还需支持字符串和混合形式的方块调色板。

打包时使用含新 Anvil 读取代码的渲染器。首次配对可从 `tools/release/package_renderer.py` 输出报告取 `manifestSha256`，给上述 26.4.1 构建命令追加 `"-PbridgeRendererManifestSha256=<64 位小写十六进制值>"`。离线安装程序会核对清单，避免误用同版本号的旧 ZIP。开发时手动指定渲染器目录需自行核对构建。

## 维护边界

每个 [targets](../fabric-bridge/targets) 子目录都是独立 Loom 子项目。目录名决定实际游戏依赖、产物、Mixin 检查对象和运行目录。`bridge_adapter` 指定编译时使用的源码目录。相同适配代码可绑定多个明确登记的游戏版本，未登记版本会报错。不要把两个版本的类放进同一 JAR。

| 维护位置 | 责任 |
| --- | --- |
| `src/core`、`src/api` | 分别以空编译类路径和 `--release 17` 编译。核心包含协议、共享内存布局、输入队列、交接状态机、材质解码、网格与图集补丁编码等。两个输出都随主 JAR 打包 |
| `src/main` | 游戏连接、场景和纹理调度、区段采集、动态顶点、设置、诊断与共享交互。通过相同签名的适配类访问具体客户端 |
| `src/legacy` | 旧版 OpenGL 纹理、即时顶点、实体与粒子、旧版窗口事件和 JNA 共享内存。`types.properties` 处理导入、对应类型名及 JVM 描述符 |
| `src/modern` | 26.x 的 GPU、渲染状态提取、着色器管线和 Java 外部函数接口 |
| `src/glfw` | 1.20.1、1.21.1 与 26.2 复用的窗口和物理键映射。其他目标使用自己的窗口后端 |
| `src/mc*/java` 与 `resources` | 版本特定的采集、手部、区段编译、世界加载、窗口与 Mixin。`gpu.properties` 处理 26.x 的类型移动。行为或调用签名变化写进 Java 适配器 |
| `src/coreContract` 与 `src/apiContract` | 只允许依赖对应的核心或公开 API。测试以 Java 17 为基线，运行安装和握手测试时还会读取目标的发布元数据 |
| `src/atlasContract` 与 `src/translatorFixture` | 共享验收断言和独立示例 Mod。各系列与版本子目录只处理对应的构造、注册和采集差异 |

`verifySharedBridge` 单独运行公共 API、运行库、安装、握手、窗口交接、刚体及采样共六项测试。测试进程的类路径不含 Minecraft、Fabric、JNA 或 LWJGL。默认使用所选目标的 Java，`-PbridgeCoreJava=17` 仅改变这六项测试使用的运行时，Gradle 和 Loom 仍需正常配置。

`verifyMinecraftTarget` 在开发命名空间检查必需的 Mixin、目标成员、参数和字节码锚点。`verifyBridgeArtifact` 再检查实际发布 JAR 的 Loader、游戏版本、映射命名空间、访问加宽器、Mixin 类版本和渲染器配对。`verifyLegacyJava17` 用 JDK 21 编译器的 `--release 17` 选项重新编译 1.21.1 的公共、GLFW 和旧版系列源码。它通过正常构建的 1.21.1 专用类解析游戏接口，能发现新增的 JDK 依赖。1.20.1 另用 JDK 17 和自身的 Minecraft 依赖完整构建和运行验收。

### 旧版采集与回归

1.20.1 和 1.21.1 的加载标志优先使用资源包覆盖，只有原版资源可见时从主 JAR 的内置图片读取。可在未安装 Fabric API 的环境单独检查标题页。

1.20.1 和 1.21.1 通过旧版模型和粒子渲染方法取得顶点，转换成与 26.x 一致的动态网格。原版图集动画从实际的纹理上传路径读取，避免按客户端时间推测插值。部分直接发出 OpenGL 调用的自定义渲染无法由顶点采集器还原。1.21.1 的 Iris 光影包列表已用 Iris 1.8.8、Sodium 0.6.13 和 Fabric API 0.116.4 联合测试。不同版本的 DH、Voxy 还需分别验证。

后续适配优先看下面几处，避免把游戏版本判断放进公共传输和调度代码。

| 接口 | 需要对照的游戏行为 |
| --- | --- |
| `McChunks`、`McGeneration`、`McRegionFiles` | 区块状态、已有区块的读取、世界生成和区域文件 |
| `McSectionCompiler`、`McBlocks` | 区段编译及缓冲区生命周期、方块与物品属性 |
| `McFrameTime`、`BridgeVertexConsumer`、`McImmediate` | 插值时间、逐顶点提交、手部及即时绘制 |
| `McResources`、`McToast`、`McIris` | 资源标识、提示界面、运行时映射和可选的光影包入口 |

### Fabric 1.20.1 的差异

`targets/1.20.1` 选择 `legacy` 和 `glfw`，复用 `mc1.21.1` 适配器中签名相同的类。旧客户端没有独立的区段编译器和加载状态管理器，因此该目标排除对应的两个基类文件，并在自己的清单中登记必需注入点。

- 区段工作线程使用旧版方块和流体渲染入口，把 `BufferBuilder.RenderedBuffer` 的顺序和排序索引交给同一套网格编码器。最后一个网格释放后再回收工作线程自有的原生缓冲区。
- 动态采集适配显式 `endVertex`、默认颜色、手部即时缓冲和旧版皮肤。切维度时由当前 `ReceivingLevelScreen` 接收场景已编译信号。鼠标视角仍由原版计算灵敏度、平滑和望远镜缩放。
- 手持方块发光从旧版 `BlockStateTag` 读取。测试世界使用格式 15 和 `functions`、`tags/functions`，退出后复查物品 `Count` 和 `tag.Damage`。验收脚本拒绝把较高数据版本的存档交给旧客户端。
- 使用 `tools/release/smoke_minecraft.py` 的 `--renderer` 指定已解压的共享目录，脚本会核对清单、程序哈希、实际子进程路径和进程归属。省略时测试该实例的受管安装。

## 接入下一个版本

1. 新建 `fabric-bridge/targets/<游戏版本>/gradle.properties`，选择最接近的系列和适配器。例如 26.x 可先写入 `bridge_adapter=mc26.3`。这会用新游戏的真实依赖编译现有适配代码。仅当编译、检查和实机验收通过时才保留复用关系。
2. 先运行单目标 `verifyMinecraftTarget`。它核对 JAR 声明、客户端版本、必需 Mixin 的目标成员、注入回调参数和字节码调用位置。遇到不兼容的 API，新增 `src/mc<版本>` 适配目录并调整该目标的 `bridge_adapter`。纯包名变化先检查 GPU 映射。避免放宽必需注入或用反射吞掉不匹配。
3. 跑全目标构建和原版天气世界测试。核对协议常量、握手、地形、灯光、HUD、动态网格、输入映射和公开 API。仅游戏 API 变化时，UE 与线协议可维持原版本。
4. 用独立 Fabric 实例和存档副本测试标题界面、进世界、第一人称、背包、F3、Esc、窗口切换和渲染器意外断开。分别从日志确认 OpenGL 或 Vulkan 实际后端与 D3D12 HUD 共享。静态检查无法验证焦点、原生资源寿命或可选模组，Sodium、Iris、DH、Voxy 还需各自对应的真实版本测试。
