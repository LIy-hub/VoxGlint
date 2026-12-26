# Translator v1 兼容验收

需要双端对账时，Minecraft 使用 JVM 参数 `-Dminecraftue.compat.trace=true`，UE 使用启动参数 `-BridgeTraceAdoption`。在一次进程会话中，按 `scene`、`kind`、`id` 对照 Fabric 的 `VoxGlint translator transfer` 和 UE 的 `VoxGlint adoption`。部件和灯各自编号。UE 的 `frame` 只表示游戏线程处理组件的帧次，不能直接和 Fabric 的 `captureFrame` 比大小。以单个对象的新增、更新、撤销和场景切换分别核对。

使用 Minecraft 26.2、Fabric Loader 0.19.5、带 `fabric-registry-sync-v0` 的 Fabric API 和测试版 VoxGlint，在可丢弃的单人存档副本运行。记录 Fabric、UE、资源包、显卡驱动、后端和远景来源的构建指纹。测试模组只使用公开 Translator API、自己的测试方块及 Fabric 入口。

```powershell
cd fabric-bridge
.\gradlew.bat verifyApiContract verifyTranslatorHost translatorFixtureJar
```

把 `build/libs/voxglint-0.31.0-translator-fixture.jar` 与候选版 VoxGlint 放入测试实例的 `mods`。进世界后朝同一方向放置以下两个对象。机器的静态底座在 Minecraft 和 VoxGlint 中均使用资源包中的铁块贴图。

```text
/setblock ~2 ~ ~ voxglint_fixture:machine[lit=true]
/setblock ~4 ~ ~ minecraft:barrel
```

| 对象或操作 | 应出现的内容 | Fabric 检查点 |
| --- | --- | --- |
| 机器点亮 | 静态底座、机身、连续旋转部件、琥珀面板和点光。底座、机身与面板保持位置 | `REPLACED`，一个点光与三组实例，转动部件独立位姿 |
| 机器熄灭 | 底座、机身、静止部件、暗面板。附近表面失去机器的点光 | 右键切换 `lit`。核对旧点光撤销，并检查第一次更换到暗面板的纹理准备 |
| 木桶 | 原版木桶上方有深色板和琥珀加号。旧端绘制深色板 | 桶和两个绘制层分开检查。`translator-part` 报告基础层和发光层的实例 ID |
| 第一次传输面板／木桶纹理 | 等待期间保留原版可采几何。机器的依赖灯随扩展几何延期 | `TEXTURE_PENDING` 到 `REPLACED` 或 `ATTACHED`。只要 `TEXTURE_PENDING` 持续，机器仍应只有静态底座与其他原版内容 |
| `fixture=hide` | 机器的动态机身、转件、面板和点光都撤销，静态底座仍在 | `INTENTIONAL_HIDE`，没有纹理等待或回调错误 |
| `fixture=missing_texture` | 仅剩静态底座，扩展点光撤销 | `RESOURCE_MISSING`、`NO_VANILLA_GEOMETRY`。盯住目标持续缺失后，聊天提供 `/voxglint native` |
| `fixture=callback_exception` | 仅剩静态底座，回调报错前写出的网格和灯一起丢弃 | `CALLBACK_EXCEPTION` 后出现 `CALLBACK_BACKOFF`。清除故障后执行 `/voxglint translators retry voxglint_fixture:machine` |
| 挖掉机器、离开区块、换维度或切回原版 | 旧场景的动态部件和灯消失 | 检查撤销、场景重置和原版恢复，重进时检查贴图与新场景身份 |

替换 `fixture` 属性时保留 `lit=true`，可验证旧灯清理。如需对照，先用 `fixture=normal` 恢复正常结果。两种资源包分别执行一轮。对旧端，缺少 API 灯时验收可用的亮面板和几何，缺少叠加层时验收基础层。过载和替换顺序可先用 `verifyTranslatorHost` 检查真实宿主代码，实机密集场景需要另外采样。

在活动世界为每种状态运行 `/voxglint inspect`、`/voxglint missed 10` 和 `/voxglint translators`。每项分别记录预期对象、Fabric 采集、资源就绪、UE 采用及屏幕观测。开启 JVM 参数 `-Dminecraftue.compat.trace=true` 可以记录 Fabric 排队的新增和撤销 ID。把这份日志同 UE 侧的采用/撤销记录按 `scene` 与 `partId` 或 `lightId` 配对。排队和采用只证明各端已处理消息，实际屏幕和同帧性还需检查。木桶、旋转部件和点光能检测出完全没有进入采集的对象。未知整合包需要根据它本身的可交互对象和画法补全期望清单。

`/voxglint status` 中，Iris 的生命周期与设置入口可分别就绪。Sodium 的设置入口在使用受识别的页面后才有观测值。Voxy 和 DH 的版本、钩子、候选、传输、UE 接纳、内存压力和原生绘制抑制分开记录。用自动选择、手动单选和退出分别核对远景来源。若切换失败，记录实际使用的内置远景或原版恢复路径。每段证据跟随制造它的游戏构建和配置。
