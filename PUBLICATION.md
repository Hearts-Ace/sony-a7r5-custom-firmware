# 当前发布范围：R5 4.85 候选

当前发布包含 R5 4.85 完整开源固件源码与构建配方（含 A7CR/FX2 ADAM AI 眼部补救与仿射修正、Aspect/Filter 菜单行 ID 冲突修复、波形图 V2 960 槽降载、DCAL DCL3 v3 12 钩子含 VPH P1 片上 CABC 与 YCbCr→RGB 矩阵控制、seqlock/全钩子 `evf_active` 修复及 FL3 Gamma 表搬迁修复）、副厂镜头 MF 贴屏白平衡校准工具与实测校准文件（`lenswb/`、`tools/lenswb-studio/`），以及 LCD 屏幕硬件校色套件（`tools/display-cal-cam/`，864B DCL3 v3）。固件 `BODYDATA.DAT` 由用户在本地构建。

- **构建与刷写指引**：请直接阅读 **[docs/GUIDE.md](docs/GUIDE.md)**（中文）或 **[docs/MODIFIED_CABLE_QUICKSTART.en.md](docs/MODIFIED_CABLE_QUICKSTART.en.md)**（English）。
- **已破解机身补充方案**：已使用 `a7r5-rea` 破解的机身见 [R5FlashWorkbench/README.md](R5FlashWorkbench/README.md)。
- **镜头白平衡与屏幕校色**：`lenswb/` 提供唯卓仕 35mm F1.2 LAB 校准文件 `LENSWB.BIN` 及免安装离线校准工具 `tools/lenswb-studio/LensWB-Studio.html`；`tools/display-cal-cam/` 提供严格断代 864B DCL3 v3 求解器 `solver/solve_dcal.py`、实机验收定版校色文件 `solver/DCAL.BIN`（`V3_PHOTO_FINAL`）、物理与校色报告（Markdown / 离线 HTML）及贴屏纯色图 `charts/mac_18_patches.html`。
- **六槽工具与声音**：`tools/r5-slots/` 仅基于当前机身新读设置执行只读检查或六槽补写；`sounds/` 包含 10 份 R5S 快门声及转换说明。

原厂固件二进制、机身备份与个人私钥不随公开源码分发。本仓库只做离线源码与工具分发，不触发任何相机操作。
