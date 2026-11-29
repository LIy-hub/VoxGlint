# 第三方组件和素材

根目录的 [Apache License 2.0](LICENSE) 适用于 VoxGlint 的自有代码和素材。下列第三方组件和素材适用各自的权利声明和许可。

## Gradle Wrapper 和 Fabric

- `fabric-bridge/gradlew`、`gradlew.bat` 和 `gradle/wrapper/gradle-wrapper.jar` 来自 Gradle，适用 Apache License 2.0。脚本保留上游版权声明，JAR 内含 `META-INF/LICENSE`。Wrapper JAR 的 SHA-256 与 Gradle 9.3.0 和 9.3.1 公布值一致，构建使用 `gradle-wrapper.properties` 指定并校验的 Gradle 9.6.0。[Gradle 上游校验值](https://gradle.org/release-checksums/)
- Fabric Loom 和 Fabric Loader 从上游 Maven 仓库解析，适用各自的 Apache License 2.0。Fabric Loader 由玩家单独安装。Sodium 是可选的运行时兼容对象，由玩家另行安装。[Fabric Loom](https://github.com/FabricMC/fabric-loom) · [Fabric Loader](https://github.com/FabricMC/fabric-loader) · [Sodium](https://github.com/CaffeineMC/sodium)

## Minecraft

VoxGlint 是独立制作的 Minecraft: Java Edition 模组。Minecraft 及其代码、纹理和其他游戏素材的权利归各自权利人。构建从上游解析用于编译的客户端依赖，运行时从玩家已经安装的游戏和资源包读取画面数据，源仓库和模组 JAR 仅分发项目自身实现。仓库中的实机截图用于展示 VoxGlint，画面所含的 Minecraft 和第三方素材继续适用原有权利和使用条款。VoxGlint 与 Mojang Studios、Microsoft 无隶属关系，未获其背书。[Minecraft EULA](https://www.minecraft.net/en-us/eula) · [Minecraft 使用指南](https://www.minecraft.net/en-us/usage-guidelines)

## Unreal Engine

VoxGlint uses Unreal® Engine. Unreal® is a trademark or registered trademark of Epic Games, Inc. in the United States of America and elsewhere.

Unreal® Engine, Copyright 1998 – 2026, Epic Games, Inc. All rights reserved.

源项目依赖单独安装的 UE 5.8.4。体积云预设和 Niagara 模板取自引擎，相关 Epic 内容依其原许可使用。Win64 发行包中的 UE 运行时、烘焙的 Epic 内容及第三方运行库适用各自条款。`WINDOWS-RUNTIME-TERMS.md` 说明使用条件，`licenses/unreal-engine/` 收录构建所用引擎安装附带的第三方许可。[Unreal Engine EULA](https://www.unrealengine.com/eula/unreal)

Win64 渲染器依赖系统安装的 Microsoft Visual C++ v14 x64 运行库。需要安装时可直接从 Microsoft 获取。[Microsoft 运行库说明](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170#latest-supported-redistributable-version)

## 可选显卡组件

DLSS、Streamline、FSR 和 XeSS 的适配代码保留在本仓库。使用各自适用于 UE 5.8 和 Win64 的官方插件，可本地构建相应的超分和帧生成功能。厂商插件包及 SDK 按各上游包所附的许可使用。[NVIDIA DLSS](https://developer.nvidia.com/rtx/dlss) · [AMD FSR for Unreal Engine](https://gpuopen.com/learn/ue-fsr/) · [Intel XeSS Unreal Engine Plugin](https://github.com/GameTechDev/XeSSUnrealPlugin/releases/tag/v3.2.1)

启用厂商插件的 Windows Shipping 包将插件模块集成到渲染器，并附上所选运行库及其声明。开发者从厂商取得适配 UE 5.8 的插件源包和 SDK。

| Windows 组件 | 随包许可 |
| --- | --- |
| NVIDIA DLSS 4.5 for Unreal Engine 8.9.0，NGX 310.9.16，Streamline 2.14.16 | NGX/DLSS 运行库适用随附的 NVIDIA RTX SDK 许可及补充条款。Streamline SDK 的许可另附在 `licenses/nvidia/`。Streamline MIT 的适用范围以其许可文本为准。UE 插件源包的使用依厂商分发条款。 |
| AMD FSR for Unreal Engine 4.1.2 | UE 插件 MIT 声明和 AMD FSR SDK 2.4 的二进制分发条款在 `licenses/amd/`。随附的上采样、帧生成和 D3D12 加载器使用各自 SDK 版本的二进制。 |
| Intel XeSS Unreal Engine Plugin 3.2.1 | UE 插件 MIT 声明、XeSS SDK 二进制条款与随附第三方声明在 `licenses/intel/`。 |

NVIDIA、AMD 和 Intel 的名称与标记归各自权利人。硬件、驱动和运行路径决定当前可用的功能和算法版本。 [NVIDIA RTX SDK 许可](https://github.com/NVIDIA/DLSS/blob/main/LICENSE.txt) · [Streamline v2.14.16 许可](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/license.txt) · [AMD FSR 4.1.2](https://gpuopen.com/learn/amd-fsr-ue-plugin-412/) · [Intel XeSS 3.2.1](https://github.com/GameTechDev/XeSSUnrealPlugin/releases/tag/v3.2.1)

## 加载画面署名

加载画面以文字标注所集成的 Unreal Engine、NVIDIA DLSS、AMD FSR 和 Intel XeSS。相关名称及商标归各自权利人。随包 NVIDIA RTX SDK 的署名、标识和再分发条件见许可第 7 节。 [NVIDIA RTX SDK 许可](https://github.com/NVIDIA/DLSS/blob/main/LICENSE.txt)

## 月面数据

真实月面由 NASA 的 CGI Moon Kit 生成。资料署名为 NASA's Scientific Visualization Studio，制图 Ernie Wright，科学贡献 Noah Petro。底层数据来自 LRO 的 LOLA 和 LROC 仪器团队，彩色拼接数据由 Arizona State University 收集。[NASA CGI Moon Kit](https://svs.gsfc.nasa.gov/4720/) · [NASA 媒体使用指南](https://www.nasa.gov/nasa-brand-center/images-and-media/)

## 星空、地球与太阳数据

- **星空**由 NASA/Goddard Space Flight Center Scientific Visualization Studio 的 Deep Star Maps 2020 生成，制图 Ernie Wright。Gaia DR2 数据来自 ESA/Gaia/DPAC。 [NASA 原始数据及完整署名](https://svs.gsfc.nasa.gov/4851/)
- **地球**使用 NASA Earth Observatory 的 Blue Marble Next Generation、Black Marble、全球云层和 GEBCO 高程，以及 NASA GIBS 的 Terra MODIS 陆水掩码。[Blue Marble](https://science.nasa.gov/earth/earth-observatory/blue-marble-next-generation/base-topography-bathymetry/) · [Black Marble](https://science.nasa.gov/earth/earth-observatory/earth-at-night/maps/) · [全球云层](https://visibleearth.nasa.gov/images/57747/blue-marble-clouds) · [GEBCO 高程](https://science.nasa.gov/earth/earth-observatory/blue-marble-next-generation/topography-bathymetry-maps/) · [NASA GIBS](https://gibs.earthdata.nasa.gov/colormaps/v1.3/MODIS_Land_Water_Mask.xml)
- **太阳**的光球纹理来自 NASA/SDO 的 HMI 日面观测。资料由 NASA/SDO 与 AIA、EVE、HMI 科学团队提供。[SDO 数据使用规则](https://sdo.gsfc.nasa.gov/data/rules.php)
