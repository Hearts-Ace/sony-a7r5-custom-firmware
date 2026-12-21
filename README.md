# Sony A7R V / R5 自定义固件 4.83 候选

**[打开在线滤镜与声音资源库（Pages）](https://hearts-ace.github.io/sony-a7r5-custom-firmware/)**

[R5 滤镜](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#filters) · [C2 滤镜](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#c2) · [M4 滤镜](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#m4) · [快门声音](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#audio)

4.83 为当前唯一固件构建，基于官方 R5 4.00，修复了 4.78–4.82 中 AI Auto 跳板覆盖 FL3 Gamma 曲线表导致高光彩色溢出/断层的问题（将 576B FL3 Profile 48 槽 `[6]` 完整 Gamma 表无损搬迁至 `SOUND` 常驻 RX 页尾部 `0x01a3adc0`，并纳入 `r5_sound_page.S` 运行时 CRC32 校验，无需重刷六槽），保留自定义滤镜（30 槽，支持相机+录像叠标与 Fn 24 槽跨版本保持）、FL2/FL3、全 12 区域 GL 模板 R6 ST 三光源（B+A1+A2）、声音、Fn、比例与裁切、实时曝光波形图 V2（`waveform-display-v2`，支持竖拍方向同步及「显示选项」内的「**信息与水平仪**」叠加开关，开启后可在全部信息、无信息、直方图与波形图界面叠加显示电子水平仪）、A7CR 2.01 AI Auto 主体识别与 A 口 LA-EA5 / 副厂镜头 AF 兼容过滤解除、**副厂矫正（分镜头白平衡校准）**（位于 **镜头补偿 → 失真补偿下方 → 副厂矫正**，冷启动从 SD 卡根目录导入 `LENSWB.BIN` 写入 eMMC，支持跨原厂镜头切换后自动恢复开启），以及 **LCD 屏幕硬件校色 DCL2 v2（`DCAL.BIN`）**（位于 **设置 → 取景器/显示屏 → 屏幕校色**，冷启动从 SD 卡根目录导入 800 字节 `DCL2` v2 格式 `DCAL.BIN` 写入 eMMC，驱动 BIONZ XR VPH P1 硬件显示管线：Gain + 3×3 MTX2 + 49×3 Gamma + 32B 四象限色度矩阵 + 1+8B 非线性增强器 + ILI7807 MIPI DSI DCS `0x55` 控制，EVF 保持 100% 原厂直通）。

- [Modified-cable quick start (English) and RP2040 firmware](docs/MODIFIED_CABLE_QUICKSTART.en.md)
- [完整源码与唯一构建入口](firmware/r5/README.md)
- [4.83 验证摘要](publication/4.83/validation.json) · [4.83 源码锁](firmware/r5/sources.lock.json)
- [LCD 屏幕贴屏校色套件 `DisplayCalCam`](tools/display-cal-cam/README.md) · [800B DCL2 v2 校色文件 `DCAL.BIN`](tools/display-cal-cam/solver/DCAL.BIN) · [A7R5 LCD 物理特性与标定文档](tools/display-cal-cam/R5_LCD_PHYSICS_AND_CALIBRATION.md)
- [副厂镜头白平衡校准与说明](lenswb/README.md) · [唯卓仕 35/1.2 LAB 校准文件 `LENSWB.BIN`（R=253, B=265）](lenswb/LENSWB.BIN) · [LensWB Studio 离线 MF 贴屏校准工具](tools/lenswb-studio/LensWB-Studio.html)
- [六槽回读与解放工具](tools/r5-slots/README.md)
- 在线资源库支持 R5 选择滤镜并下载整合 BIN，C2/M4 单滤镜下载，以及快门声试听、下载与转换。
- [当前单滤镜目录](filters/README.md)：按网页分类保存，每款只保留最新 BIN 与描述 JSON
- [声音安装与文件目录](sounds/README.md) · [全部声音 ZIP](sounds/R5-Sounds-4.55.zip)
- [常用十五款合并包](filter-bundles/常用十五款.bin) · [槽位说明](filter-bundles/常用十五款.json)

本项目以魔改线方案为主，不再提供macOS刷写工作台；六槽工具仅用于独立读取和限定设置修复，固件本身不自动补槽。

```sh
python3 -m pip install -r firmware/r5/requirements.txt
python3 firmware/r5/build.py --inputs /path/to/inputs.json --output /path/to/new-output --stage all
```

构建使用仓库自带的**完整开源源码与配方**，外部只需**原厂 R5 4.00 升级包（含 A7CR 2.01 供体）**、通用工具链（`clang`、`e2fsck`、Python 依赖）以及**用户自行生成（或自备）的 RSA 签名密钥对**。**不需要获取作者的公钥或私钥**，也不包含任何受版权保护的原厂二进制或个人设备备份。

> **跨平台编译说明**：不同操作系统（如 Windows 与 macOS）或不同版本的 `clang` 编译出的 `AP`、`CP`、分区及 `BODYDATA.DAT` 哈希值可能与作者本机记录不完全一致，这是正常编译器差异，**不要求跨平台编译产物字节级哈希一致**；只需保证原厂输入校验通过、构建无报错、封装后的 `BODYDATA.DAT` 通过解密/CRC/只读文件系统检查及用户自有公钥验签即可。

公开范围为全部固件源码、设备工具、滤镜 BIN、镜头白平衡与 LCD 屏幕贴屏校准工具/纯色图/校准文件、资源描述、R5S 音频及校验摘要。色彩拟合训练台等离线研究工具不在本仓库范围，不影响固件完整构建与使用。

来源和许可见[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。


滤镜不再按发布日期分包。更新filters/内的BIN与同名描述JSON后，网页运行时自动读取；新增资源无需重新部署Pages。
