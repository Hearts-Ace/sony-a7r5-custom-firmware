# Sony A7R V 4.81：完整源码与唯一构建入口

以官方 R5 4.00 原始固件（及 A7CR 2.01 供体输入）为唯一二进制输入，不以任何历史定制固件作为构建输入。

## 唯一构建入口

```sh
python3 -m pip install -r firmware/r5/requirements.txt
python3 firmware/r5/build.py --inputs /path/to/inputs.json --output /path/to/new-output --stage all
```

- 源码锁与版本身份：`sources.lock.json`（229 项）、`validation.lock.json`（`4.81`）。
- 构建阶段：`01-components`（AP/CP/AVCAM/MPR）→ `02-af`（AI Auto + LA-EA5 AF）→ `03-waveform`（波形图 V2 + 水平线 + LENSWB + DCAL）→ `04-partitions` → `05-package`（`BODYDATA.DAT`）。

## 当前 4.81 核心功能与模块

1. **自定义滤镜与三光源（AP / CP）**
   - 30 槽自定义滤镜（AP + CP 全链路 1..30 槽，支持相机 + 录像叠标 `\ue662` 与 Fn 24 槽跨版本保持）。
   - FL2 / FL3、全 12 区域 GL 模板 R6 ST 三光源（B + A1 + A2）。
2. **扩展裁切比例与自定义音频（AP / AVCAM / MPR）**
   - 扩展纵横比及双格式（RAW / JPEG / HEIF）与 APS-C S 档精确裁切尺寸。
   - 异步 Start / Stop 音频与重启恢复（`r5sound_runtime.c`、`r5_shutter_scheduler.c`）。
3. **实时曝光波形图 V2 与直方图水平线（`waveform/`）**
   - `waveform-display-v2`（ASP2 裁切测光桥接 + 竖拍方向同步）及「显示选项 → 直方图水平线」开关（`mkey=0x446 / apid=0x081d`）。
4. **AI Auto 主体识别与 A 口对焦（`af_port/`）**
   - 移植 A7CR 2.01 AI Auto 主体识别与 A 口 LA-EA5 / 副厂镜头 AF 兼容过滤解除。
5. **副厂矫正：分镜头白平衡校准（`ap/r5_lenswb.c`、`tools/lenswb/`）**
   - 菜单位置：`镜头补偿 → 失真补偿下方 → 副厂矫正`（`0x638` / 行 ID `0x1680`）。
   - 冷启动从 SD 卡根目录导入 `LENSWB.BIN` 写入 eMMC，支持最多 10 支镜头按 EXIF 型号精确匹配与实时开/关。
6. **LCD 屏幕硬件校色（`ap/r5_dcal.c`、`common/r5_dcal_proto.h`、`waveform/`）**
   - 菜单位置：`设置 → 取景器/显示屏 → 屏幕校色`（`0x639`）。
   - 冷启动从 SD 卡根目录导入 712 字节 `DCL2` 格式 `DCAL.BIN` 写入 eMMC（0 字节文件清空复位），驱动 BIONZ XR VPH P1 硬件显示管线（3 处 VPH P1 钩子 `0x00bef1e0..0x00bef1f8`）；EVF 保持 100% 原厂直通。
