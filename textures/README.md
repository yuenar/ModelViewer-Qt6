# Textures 目录

随仓库分发的纹理素材库：根目录约 39 张 `.jpg` / `.png` / `.bmp`（如 `brickwall.jpg`、`checker.png`、`wood2.png`、`metal.png`、`toy_box_diffuse.png`），另有 4 个子目录：

| 子目录 | 内容 |
|---|---|
| `envmap/` | 环境贴图；`floor/` 地面与 `skyboxes/`（含 `HDRI/`、`DallasW`、`Earth`、`Yokohama` 等多组天空盒） |
| `lightmaps/` | 按材质名分组的光照贴图（如 `Plastic007_2K-PNG`、`planks_brown_10_2k_png`、`castle_brick_02_red_2k_png`） |
| `materials/` | PBR 材质图集（如 `gold`、`Bronze`、`Copper-scuffed_bl`、`rusted_iron`） |
| `patterns/` | `hatch_01.png` … `hatch_04.png` 图案 |

`envmap/skyboxes/readme.txt` 另有天空盒素材说明。

## 与代码的关系

当前源码不会默认从本目录加载资源：程序化天空盒在着色器内生成；HDRI 环境由 `src/loader/EnvironmentMap.cpp` 加载用户选择的文件；模型贴图来自 Assimp 导入的材质。本目录主要作为素材库与测试参考保留。
