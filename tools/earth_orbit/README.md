# 轨道地球贴图

各套观测数据使用同一套等距柱状坐标。左边界为西经 180°，上边界为北纬 90°。地表、云和夜光取自不同观测时期。

| 输入 | 原始分辨率 | 数据 |
| --- | ---: | --- |
| `albedo.jpg` | 21600 × 10800 | 2004 年 7 月 Blue Marble Next Generation。MODIS 地表合成，辅以地形和海底地形。[NASA 数据页](https://science.nasa.gov/earth/earth-observatory/blue-marble-next-generation/base-topography-bathymetry/) · [原图](https://assets.science.nasa.gov/content/dam/science/esd/eo/images/bmng/bmng-topography-bathymetry/july/world.topo.bathy.200407.3x21600x10800.jpg) |
| `cloud.tif` | 8192 × 4096 | Blue Marble 全球卫星云图。原站下载超时时采用镜像，文件 SHA-256 为 `d137775d8966ab8d443fd5126dc6e7ad72072bc1ed50555c5818d221735daf0f`。[NASA 原图](https://eoimages.gsfc.nasa.gov/images/imagerecords/57000/57747/cloud_combined_8192.tif) · [镜像](https://raw.githubusercontent.com/voltura/voltura-worlds/refs/heads/main/assets/orbit/earth-clouds-8192.tif) |
| `night.jpg` | 13500 × 6750 | 2016 年 Black Marble，Suomi NPP VIIRS。提取夜光信号并扣除底图亮度。[NASA 数据页](https://science.nasa.gov/earth/earth-observatory/earth-at-night/maps/) · [原图](https://assets.science.nasa.gov/content/dam/science/esd/eo/images/imagerecords/144000/144898/BlackMarble_2016_3km.jpg) |
| `elevation.jpg` | 21600 × 10800 | NASA 发布的 GEBCO 陆地高程灰度图。用于微地形明暗和补全 MODIS 南极陆地覆盖。[NASA 数据页](https://science.nasa.gov/earth/earth-observatory/blue-marble-next-generation/topography-bathymetry-maps/) · [原图](https://assets.science.nasa.gov/content/dam/science/esd/eo/images/bmng/topography/gebco_08_rev_elev_21600x10800.jpg) |
| `water.png` | 10240 × 5120 | 2015 年 NASA GIBS Terra MODIS 陆水掩码，EPSG:4326，矩阵 `250m/4`。脚本可缓存并拼接 200 个瓦片。[NASA 类别映射](https://gibs.earthdata.nasa.gov/colormaps/v1.3/MODIS_Land_Water_Mask.xml) · [瓦片服务](https://gibs.earthdata.nasa.gov/wmts/epsg4326/best/1.0.0/WMTSCapabilities.xml) |

## 重建

在装有 Pillow 和 NumPy 的 Python 环境下，从项目根目录运行。将输入表中的源文件放入 `$earthSources`，并将 `$earthOutput` 指向生成目录。已有 `water.png` 时会直接使用该文件。可用 `--width 4096` 生成 4K 版本。

```powershell
python tools/earth_orbit/prepare_earth_data.py $earthSources $earthOutput --fetch-water
$env:MCUE_SPACE_ONLY = '1'
$env:MCUE_EARTH_TEXTURES = $earthOutput
& "$engineRoot/Engine/Binaries/Win64/UnrealEditor-Cmd.exe" "$projectFile" -run=pythonscript "-script=$projectDir/Scripts/create_mc_materials.py" -nullrhi -unattended -nop4 -NoLiveCoding
```

材质生成器会导入 `T_Earth_Albedo.png` 和 `T_Earth_DataPack.tga`，然后重建 `M_CirrusSky` 和 `M_McSkyDome`。TGA 保留高程为零时其他通道的值。项目已有纹理时，仅设置 `MCUE_SPACE_ONLY=1` 即可复用它们。

- `T_Earth_Albedo` 为 BC7、sRGB、RGB。U 经度 Wrap，V 纬度 Clamp。
- `T_Earth_DataPack` 为线性、无块压缩的 BGRA8。采样后的 R 为水体，G 为云，B 为夜光，A 为高程。寻址与底图一致。
- `/Game/SolarSky/MF_SolarDisk` 读取 2024-05-09 01:00 UTC 的 4096 × 4096 HMI Flattened Intensitygram，保留 AR 3664。原太阳包的 512 × 512 米粒组织贴图由程序生成，随时间平移采样。两张贴图在 DX12 上均为线性 G8。[NASA/SDO 与 HMI 团队的日面原图](https://sdo.gsfc.nasa.gov/assets/img/browse/2024/05/09/20240509_010000_4096_HMIIF.jpg)
