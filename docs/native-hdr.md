# VoxGlint 原生 HDR 验证

## 输出约定

Windows 的 `r.AllowHDR=1` 仅允许引擎使用 HDR。每个游戏实例的 `minecraftue-graphics.txt` 决定是否请求。全局光照、曝光、泛光、原版亮度和色彩预设保持各自设置。未配置或关闭时，普通 SDR 仍直接绘制原有 Canvas，游戏特效使用 SDR 着色器分支。

| 配置 | 默认值 | 范围与含义 |
| --- | --- | --- |
| `hdrOutput` | 0 | 0 关闭，1 自动，2 开启。开启仍要求 Windows 已启用 HDR |
| `hdrPeakNits` | 0 | 0 使用屏幕峰值，手动可设 200–10000 尼特。未报告峰值时自动模式退回 SDR，开启模式使用 1000 尼特 |
| `hdrPaperWhiteNits` | 203 | 80–500 尼特，生效值不超过峰值 |
| `hdrUiNits` | 203 | 同上，独立控制 HUD |
| `hdrCalibrationRequest` | 0 | 实例内事件编号。奇数开始，偶数结束。启动时忽略旧请求，12 秒自动关闭 |

打开同一实例的 `minecraftue-quality.txt.effective`，核对 `RendererPid`、`HdrFormat`、`HdrReason` 和三项实际亮度。只有 `Active` 表示视口与 D3D12 交换链格式检查通过。`Switching` 表示切换中，`NoDisplay` 表示无可用窗口或屏幕，`NoHDR` 表示当前屏幕未处于系统 HDR 模式，`NoPeak` 表示亮度元数据不可用，`Unsupported` 表示平台、图形后端或离屏运行不支持，`Disabled` 表示引擎禁用了 HDR，`Failed` 表示格式协商失败。更换屏幕时以窗口覆盖面积最大的屏幕为准。

切换时先暂停帧生成，等待一帧释放旧的 UI 资源，再通过 UE 的显示设置应用峰值与两种参考白。普通 HUD 用线性光混合。HDR10 下先解码 PQ 再合成，scRGB 下直接混合。帧生成使用厂商的独立 UI 接口，生成帧的半透明边界还需要在对应硬件上核验。开发版从 RGB10 切为 FP16 后，原 FSR 交换链的 UI 管线可能无法用于新格式，此时暂停帧生成。切回原像素格式可恢复。发行版常用的 RGB10 SDR 和 HDR10 可以保留相同像素格式。

## 可复现检查

使用当前构建、独立输出目录和空闲的回环端口。测试会创建自己的窗口、临时设置和世界回放，不修改 Windows HDR 开关。请在工程根目录运行。

```powershell
# Windows HDR 已打开，使用开发版的真实 D3D12 窗口
.\ue-renderer\Scripts\Test-NativeHdr.ps1 -Output D:\QA\HDR-scRGB -Expected scRGB
# 引擎强制关闭 HDR，自动与手动请求均应返回 SDR
.\ue-renderer\Scripts\Test-NativeHdr.ps1 -Output D:\QA\HDR-disabled -Expected Disabled
# 在系统 SDR 屏幕上，使用 -Expected NoHDR
# 打包的 Windows 游戏，传入实际二进制而非根目录的引导程序
.\ue-renderer\Scripts\Test-NativeHdr.ps1 -Output D:\QA\HDR-PQ -Expected HDR10 -ShippingBinary 'D:\QA\renderer\MinecraftUEViewer\Binaries\Win64\MinecraftUEViewer-Win64-Shipping.exe'
```

- UE 自动化组 `MinecraftUEViewer.HDR` 需要 D3D12，允许 `-RenderOffscreen`。覆盖屏幕选择、亮度范围、HDR 截图转换、FSR 格式保护以及 scRGB 和 PQ 的 GPU 合成。`GameplayDecodePQ` 单独验证特效着色器，检查 10 位 PQ 输入的 200 尼特白色在 FP16 scRGB 中接近 2.5，并检查有偏移的视口边界。校准图绕过了这个解码步骤。
- 窗口测试依次检查 SDR、自动 HDR、Boss 雾、校准、取消、恢复 SDR、重新启用、断开连接、重连和退出。退出后检查独立用户目录中的 HDR 开关。加 `-ExitInSdr` 可在恢复 SDR 后直接断开。用 `-Backend DLSS` 或 `-Backend XeSS` 检查不同后端的交换链，默认保持帧生成关闭。加 `-FrameGeneration` 可要求 FSR 在 HDR 和恢复的 SDR 中均进入 2 倍模式。仅在兼容组合运行该项。
- 开发版使用 `-BridgeHdrCaptureExr` 为指定 PNG 的视口抓帧保留一份 scRGB EXR。脚本依赖 Python、FFmpeg 和 ffprobe 检验近黑阶、纸白、界面白、峰值和峰值以上的加号。这里检查的是送往显示链路的数值，面板物理亮度需要测量仪器。Shipping 不启用调试读回。
- 在回放的校准图上，`validate_hdr_calibration.py --probe-hud` 另测两块从 Minecraft 共享纹理合成的白色，其中一块透明度为 128/255。自己在游戏里截取的校准图没有这两块测试样本。
- SDR 回归使用相同配置、场景二进制和相机，在改动前后分别重复运行 `Run-WaterP2Fixture.ps1 -Fixture dry -FixedExposure -Quality Performance`。比较跨版本差异与同版本重复运行的波动，单独检查阴影边缘。动态场景不能单凭 PNG 哈希判断。
- 实机补测应包含真实 Minecraft 设置页、背包、受伤、着火、传送门、夜间、水下、窗口与无边框切换、HDR 与 SDR 混合多屏，以及受支持的显卡和插件组合。
