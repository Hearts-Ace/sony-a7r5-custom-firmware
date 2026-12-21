# Sony A7R V / R5 自定义固件 4.81 候选

**[打开在线滤镜与声音资源库（Pages）](https://hearts-ace.github.io/sony-a7r5-custom-firmware/)**

[R5 滤镜](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#filters) · [C2 滤镜](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#c2) · [M4 滤镜](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#m4) · [快门声音](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#audio)

4.81 为当前唯一固件构建，基于官方 R5 4.00，保留自定义滤镜（30 槽，支持相机+录像叠标与 Fn 24 槽跨版本保持）、FL2/FL3、全 12 区域 GL 模板 R6 ST 三光源（B+A1+A2）、声音、Fn、比例与裁切、实时曝光波形图 V2（`waveform-display-v2`，支持竖拍方向同步及「显示选项」内的「直方图水平线」叠加开关）、A7CR 2.01 AI Auto 主体识别与 A 口 LA-EA5 / 副厂镜头 AF 兼容过滤解除、**副厂矫正（分镜头白平衡校准）**（位于 **镜头补偿 → 失真补偿下方 → 副厂矫正**，冷启动从 SD 卡根目录导入 `LENSWB.BIN` 写入 eMMC），并新增 **LCD 屏幕硬件校色（`DCAL.BIN`）**（位于 **设置 → 取景器/显示屏 → 屏幕校色**，冷启动从 SD 卡根目录导入 712 字节 `DCL2` 格式 `DCAL.BIN` 写入 eMMC，驱动 BIONZ XR VPH P1 硬件显示管线，EVF 保持 100% 原厂直通）。

- [Modified-cable quick start (English) and RP2040 firmware](docs/MODIFIED_CABLE_QUICKSTART.en.md)
- [完整源码与唯一构建入口](firmware/r5/README.md)
- [4.81 验证摘要](publication/4.81/validation.json) · [4.81 源码锁](firmware/r5/sources.lock.json)
- [LCD 屏幕贴屏校色套件 `DisplayCalCam`](tools/display-cal-cam/README.md) · [A7R5 LCD 物理特性与标定文档](tools/display-cal-cam/R5_LCD_PHYSICS_AND_CALIBRATION.md)
- [副厂镜头白平衡校准文件与四色块色卡](lenswb/README.md) · [唯卓仕 35/1.2 LAB 校准文件 `LENSWB.BIN`](lenswb/LENSWB.BIN) · [四色块色卡 PNG](lenswb/lenswb_chart_4patch_a4_300dpi.png) · [四色块色卡 SVG](lenswb/lenswb_chart_4patch_a4.svg)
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

构建使用仓库自带源码和配方，外部只需散列匹配的原厂 R5 4.00 输入、签名材料与工具链。签名、CRC、只读文件系统和全部解密明文已通过核验。独立重建的四个组件、四个分区和完整 DAT 与本地交付一致。取景回放使用模拟的确认信号。

公开范围为固件源码、设备工具、滤镜BIN、镜头白平衡校准文件与色卡、资源描述、R5S音频及校验摘要。色彩拟合方案、训练台、模拟算子、训练数据和相关研究源码不在本仓库发布。完整DAT/AP/CP、机身备份、签名材料及设备原始日志不发布。独立照片/PPLUT分支未合入。

来源和许可见[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。


滤镜不再按发布日期分包。更新filters/内的BIN与同名描述JSON后，网页运行时自动读取；新增资源无需重新部署Pages。
