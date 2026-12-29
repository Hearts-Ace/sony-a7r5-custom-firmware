# Sony A7R V / R5 自定义固件 4.85 候选

**[打开在线滤镜与声音资源库（Pages）](https://hearts-ace.github.io/sony-a7r5-custom-firmware/)**

[R5 滤镜](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#filters) · [C2 滤镜](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#c2) · [M4 滤镜](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#m4) · [快门声音](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#audio)

---

## 快速开始（按你的机身状态二选一）

- **未破解机身 / 从零开始（推荐）**：阅读 **[中文一站式构建与魔改线刷写指南](docs/GUIDE.md)**（[English Quick Start](docs/MODIFIED_CABLE_QUICKSTART.en.md)），含环境安装、一键生成签名密钥、本地构建命令、RP2040 魔改线接线与常见问题排查。
- **已用 `a7r5-rea` 破解机身**：阅读 **[已破解机身补充打包提示词](R5FlashWorkbench/README.md)**，复用你本机已有密钥构建 4.85。

> 签名只需本机自建 RSA-2048 密钥对（或复用本机已有密钥），**无需向作者获取密钥**；构建通过本地检查与验签即可使用。

---

## 4.85 核心功能

基于官方 R5 4.00 构建，包含：

- **AI 对焦升级**：移植 A7CR 2.01 / FX2 AI Auto 主体识别、A 口 LA-EA5 / 副厂镜头 AF 兼容，以及 4.85 新增的人体姿态颈部遮挡眼部补救（KP 14/15）与候选框仿射裁剪缩放修正。
- **自定义滤镜与 FL2/FL3**：30 槽自定义滤镜（支持相机+录像叠标与 Fn 24 槽跨版本保持）、FL2/FL3（含 FL3 Gamma 表搬迁修复）、全 12 区域 GL 模板 R6 ST 三光源（B+A1+A2）。
- **实时曝光波形图 V2 与水平仪**：45 bins / 960 Sprite 槽轻量化渲染（关闭波形时 CP 恢复原厂直通）、竖拍方向同步，以及「显示选项 → **信息与水平仪**」叠加开关（LCD + EVF）。
- **扩展纵横比与自定义快门声**：65:24 / 2.39:1 / 5:4 / 4:5（4.85 修复与滤镜菜单行 ID `0x1660` 冲突）、双格式 RAW/JPG/HEIF 支持，以及自定义 Start/Stop 声音。
- **副厂矫正（分镜头白平衡）**：位于 **镜头补偿 → 失真补偿下方 → 副厂矫正**，SD 卡根目录导入 `LENSWB.BIN` 写入 eMMC，支持跨原厂镜头切换自动恢复。
- **LCD 屏幕硬件校色（DCL3 v3）**：位于 **设置 → 取景器/显示屏 → 屏幕校色**，SD 卡根目录导入 864B `DCAL.BIN` 写入 eMMC（严格断代，不再兼容旧 800B DCL2 v2），驱动 BIONZ XR VPH P1 全 12 处硬件管线（含片上 CABC 主引擎/子块、YCbCr→RGB 矩阵、四象限色度、非线性增强器、Gain/MTX2/Gamma；EVF 保持原厂直通）。

---

## 常用文档与资源

- [一站式构建与魔改线刷写指南（中文）](docs/GUIDE.md) · [Modified-Cable Quick Start (EN)](docs/MODIFIED_CABLE_QUICKSTART.en.md)
- [固件源码与构建说明](firmware/r5/README.md) · [4.85 验证摘要](publication/4.85/validation.json)
- [RP2040 魔改线桥接固件 `uart_boot.uf2`](tools/rp2040-bridge/README.md) · [六槽回读与解放工具](tools/r5-slots/README.md)
- [LCD 屏幕贴屏校色套件 `DisplayCalCam`](tools/display-cal-cam/README.md) · [864B 校色文件 `DCAL.BIN`](tools/display-cal-cam/solver/DCAL.BIN) · [LCD 物理特性文档](tools/display-cal-cam/R5_LCD_PHYSICS_AND_CALIBRATION.md)
- [副厂镜头白平衡校准](lenswb/README.md) · [唯卓仕 35/1.2 LAB `LENSWB.BIN`](lenswb/LENSWB.BIN) · [LensWB Studio 离线校准工具](tools/lenswb-studio/LensWB-Studio.html)
- [单滤镜目录](filters/README.md) · [常用十五款合并包](filter-bundles/常用十五款.bin)（[槽位说明](filter-bundles/常用十五款.json)） · [快门声音目录](sounds/README.md)（[全部声音 ZIP](sounds/R5-Sounds-4.55.zip)）

---

## 极简构建命令

完整准备步骤与报错排查请见 [docs/GUIDE.md](docs/GUIDE.md)：

```sh
python3 -m pip install -r firmware/r5/requirements.txt
python3 firmware/r5/build.py \
  --inputs /path/to/inputs.json \
  --a7cr-dat /path/to/A7CR_2.01_BODYDATA.DAT \
  --donor-cache /path/to/donor-cache \
  --output /path/to/new-output \
  --stage all
```

本仓库仅分发源码、工具与滤镜/声音资源，不含原厂固件二进制或个人备份。来源和许可见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。滤镜更新后由 Pages 运行时自动读取，无需重新部署。

## 许可

本仓库原创代码按根目录 [PolyForm Noncommercial License 1.0.0](LICENSE) 发布，**仅限非商业用途**；商业使用需另行取得版权持有人的授权。第三方代码、Sony 固件、原始镜像、签名材料等遵循各自声明，详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
