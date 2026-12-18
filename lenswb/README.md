# 副厂镜头白平衡校准（4.80 副厂矫正）

适用于 R5 自定义固件 **4.80** 的 **镜头补偿 → 失真补偿下方 → 副厂矫正** 功能。

## 文件说明

- **[`LENSWB.BIN`](LENSWB.BIN)**（与 [`Viltrox-AF-35-1.2-LAB-FE/LENSWB.BIN`](Viltrox-AF-35-1.2-LAB-FE/LENSWB.BIN) 相同）：唯卓仕 35mm F1.2 LAB（`Viltrox AF 35/1.2 LAB FE`）以索尼 `FE 24-70mm F2.8 GM II` 为基准实机标定完成的校准文件（`R_Q8 = 250`，`B_Q8 = 270`，84 B，CRC32 `0xf703bbef`）。
- **[`lenswb_chart_4patch_a4_300dpi.png`](lenswb_chart_4patch_a4_300dpi.png)**：四色块校准色卡（A4 300 DPI PNG，可用于打印或全黑环境屏显拍摄）。
- **[`lenswb_chart_4patch_a4.svg`](lenswb_chart_4patch_a4.svg)**：四色块校准色卡矢量版（SVG）。
- **校准求解与打包脚本**：[`firmware/r5/tools/lenswb/lenswb_tool.py`](../firmware/r5/tools/lenswb/lenswb_tool.py)。

## 安装与使用

1. 将 `LENSWB.BIN` 拷贝到 SD 卡**根目录**。
2. 装上对应镜头后**断电冷启动开机**（固件仅在冷启动时读取 SD 卡根目录 `LENSWB.BIN` 并原子写入机内 eMMC）。
3. 进入相机菜单 **镜头补偿 → 失真补偿下方 → 副厂矫正**，切换 **关 / 开** 即可实时生效。
4. 如需清空机内校准表，在 SD 卡根目录放入一个 **0 字节的 `LENSWB.BIN`** 并断电冷启一次即可。

## 参数机制（实机验证）

- 索尼 CP 会将机内预设白平衡增益**乘以** `lens_X_q8 / 256`（`R_Q8` 越小越减红，`B_Q8` 越大越提蓝）。
- 索尼原厂调用点（BK4 `0x02a40000` `+0xd10 / +0xd12`）对 `R_Q8` 和 `B_Q8` 执行严格区间校验 **`209 .. 303`**，超出此区间会被原厂回退为 `256`。
- `LENSWB.BIN` 最多支持同时写入 **10 支镜头**，按镜头上报的精确 EXIF `LensModel` ASCII 字符串匹配。
