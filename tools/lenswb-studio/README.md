# LensWB Studio · Sony R5 4.80 副厂镜头色彩校准工具（跨平台免安装版）

支持 **macOS / Windows / Linux**，**无需安装 Python 或任何第三方依赖**，解压后双击 `LensWB-Studio.html` 即可在浏览器中 100% 本地离线使用。

## 快速开始

- 直接双击打开 [`LensWB-Studio.html`](LensWB-Studio.html)（Chrome / Edge / Safari / Firefox 均可），或分发压缩包 [`LensWB-Studio-v1.0-CrossPlatform.zip`](LensWB-Studio-v1.0-CrossPlatform.zip)。

## 内置功能（全部纯本地离线计算）

1. **镜头校准**：点击或拖入「目标 RAW（基准镜头）」和「待矫正 RAW（副厂镜头）」（支持未压缩 12/14/16-bit `.ARW`），内置纯前端解析器自动识别四角回字定位标、3×3 透视校正、自动定向与 80% 截尾线性均值解算 `R_Q8` / `B_Q8`（校验 Sony CP `209..303` 合法区间），支持拖拽角点实时微调。
2. **配置库 & 合并**：本地持久化管理镜头配置，支持多选导入合并多个 `LENSWB.BIN`、手动添加/编辑/删除、JSON 备份，勾选最多 10 支镜头一键合并导出标准 `LWBC v1`（含 IEEE CRC32）或 0 字节清空文件。
3. **定位色卡**：一键纯黑全屏展示矢量 4 色定位卡（可直接对着屏幕拍摄，按 `ESC` 退出），支持现场生成并下载 A4 300dpi `PNG` 与矢量 `SVG`。

## 上机导入

将导出的 `LENSWB.BIN` 放到 SD 卡根目录，关机冷启动相机自动导入 eMMC，随后在相机菜单 **镜头补偿 → 副厂矫正** 开启即可生效。
