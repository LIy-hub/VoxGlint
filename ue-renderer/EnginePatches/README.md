# UE 5.8.4 本地补丁

基线为 5.8.4-release 源码包，Build.version 的 Changelist 为 0，CompatibleChangelist 为 55116800。脚本使用本地 UE 源码生成差异文件。请勿提交生成的 UE 源码或完整差异文件。

把 UE 源码目录命名为 UnrealEngine-5.8.4-release。Windows 可放在 VoxGlint 同级、用户 Downloads、D 盘或 C 盘根目录。安装 Git for Windows 和 UE 所需的 C++ 工具链后，在项目根目录运行 `./Start-Bridge.ps1`。也可用 `-EngineRoot` 指定路径。Mac 默认使用用户 Downloads 下的源码，运行 `./Start-Bridge-Mac.sh`。两端都支持 UE_ROOT，指向包含 Engine 的目录。

启动及 Windows 打包时自动校验版本和文件，首次应用补丁，后续由 UBT 检查增量编译。Windows 首次缺少引擎依赖时会运行 GitDependencies 下载。版本或校验不匹配时保留本地修改并停止。仅需打补丁时，在 Bash 中执行 `bash ue-renderer/EnginePatches/Apply.sh "$UE_ROOT"`。回退时同步还原项目代码和清单中列出的七个引擎文件。

每个场景在渲染线程注册一个 RGBA32F 纹理，宽度 512。每节点三个 texel，依次存储最小点和逃逸索引、最大点和类型、以 2 为底的消光系数或网格偏移。负系数表示对应通道完全不透光。场景销毁前传空指针注销。平面网格每格一个单位，沿轴最多 16 格。
