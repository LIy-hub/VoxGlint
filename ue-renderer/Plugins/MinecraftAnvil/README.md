# MinecraftAnvil

UE5 Win64 运行时插件。读取 Minecraft Java 版 1.18 起的 `sections` 格式，也支持 1.17.1 的 `Level.Sections`、`Palette`、`BlockStates` 和数值群系。方块坐标使用存档原始 Y，采样范围为 -64 至 319。路径可指向世界、维度或 `region` 目录。维度查询支持 `dimensions/<namespace>/<path>/region` 以及旧版 `region`、`DIM-1/region`、`DIM1/region`。

## 控制台验证

```text
mcue.Anvil.Benchmark "D:/Minecraft/saves/My World" -16 16
mcue.Anvil.Benchmark "D:/Minecraft/saves/My World" -16 16 "D:/AnvilCache" "D:/AnvilMaterials.json"
```

坐标单位为区块，扫描范围在两轴上均为 `[中心 - 16, 中心 + 15]`。指定新的缓存目录可测冷启动，使用同一目录重启 UE 再执行同一命令可测热缓存。`-` 可代替缓存目录参数以使用默认路径 `Saved/MinecraftAnvil`。

`LogMinecraftAnvil` 输出解析与缓存耗时、解析/命中/缺失/跳过的区块数、按非空气体素计算的剔除率、降采样后的样本数和本次成功读取或写入的缓存总字节数。帧时间取 GameThread 的引擎帧开始至结束，扣除引擎限帧等待。命令先采集 60 帧作为基线，再记录请求期间的 P95、峰值、样本帧数和提交耗时。

## C++ 接口

模块依赖中加入 `MinecraftAnvil`，包含 `MinecraftAnvil.h`，在 GameThread 调用 `IMinecraftAnvilModule::Get().LoadAsync(Request)`。在 `TFuture::IsReady()` 为真时调用 `Consume()`。结果按 Z 优先排列，通过 `FLoadResult::GetSamples(Tile)` 获取相应区块的连续样本。`LocalIndex` 使用 Minecraft 的 X/Y/Z 轴，X/Z 为区块局部索引，Y 为世界高度。RGBA、粗糙度和发光强度以线性 8 位值存储，天空光保留 0–15。

判定使用六面邻居和 `SkyLight`。已知的空气、透明方块和水都能暴露相邻体素，缺失或无法读取的相邻区块视为未知。每个 2×2×2 单元保留一枚真实体素，优先最高 Y，同高时按 Z、X 取首个。洞壁、透明方块和水会按同一暴露规则保留。缓存每片覆盖 8×8 个区块，记录相关 `.mca`（包括边界依赖）的文件时间戳、头部指纹，以及外部 `.mcc` 的文件状态。文件变动会使相关分片重新解析，无法稳定读取的数据会在后续请求重试。

Clipmap 网格工作线程使用 `OpenTileReader` 按需读取 8×8 区块缓存页，保留 1 格坐标的外部表面、树冠、水体和建筑轮廓。主世界剔除深层封闭洞穴，下界保留洞壁。区块写入造成内容不一致时重新读取该页，连续失败的区块跳过并记录。缓存页按真实维度目录和读法隔离，世界切换释放内存中的数据，磁盘缓存凭文件状态校验后可重用。

## 自定义映射

内置映射包含常见方块与群系色，其余方块使用近似属性。可通过可选 JSON 为方块 ID 或完整状态指定属性，状态属性名按字典序书写。群系色使用 sRGB 十六进制并在使用时转为线性值。方块的 `linearRGBA`、`roughness` 和 `emissive` 取值为 0–1，`tint` 可选 `none`、`grass`、`foliage` 或 `water`。可为自定义空方块设置 `isAir: true`。

```json
{
  "blocks": {
    "minecraft:redstone_lamp[lit=true]": {
      "linearRGBA": [0.9, 0.35, 0.08, 1],
      "roughness": 0.7,
      "emissive": 0.9,
      "isWater": false,
      "isOpaque": true
    }
  },
  "biomes": {
    "minecraft:swamp": {
      "grass": "#6A7039",
      "foliage": "#6A7039",
      "water": "#617B64"
    }
  }
}
```
