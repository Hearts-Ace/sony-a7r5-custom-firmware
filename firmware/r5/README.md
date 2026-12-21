# Sony A7R V 4.83：完整源码与唯一构建入口

以官方 R5 4.00 原始固件（及 A7CR 2.01 供体输入）为唯一二进制输入，不以任何历史定制固件作为构建输入。

## 唯一构建入口

```sh
python3 -m pip install -r firmware/r5/requirements.txt
python3 firmware/r5/build.py --inputs /path/to/inputs.json --output /path/to/new-output --stage all
```

- **完整开源边界**：本目录包含构建自定义固件所需的全部源码、补丁与配方；外部仅需原厂 R5 4.00 / A7CR 2.01 官方固件输入、`clang`、`e2fsck` 及 Python 依赖。
- **签名密钥自建**：构建与封装**无需获取作者的公钥或私钥**，请直接使用用户自行生成的 RSA-2048 密钥对（或本机已有破解密钥）配置 `inputs.json` 中的 `public_key` / `private_key`；`sony_public_key` 从官方 R5 4.00 升级包提取。
- **跨平台编译哈希说明**：不同操作系统（如 Windows 与 macOS）或不同版本的 `clang` 生成的 `AP` / `CP` / 分区 / `BODYDATA.DAT` 哈希可能与 `validation.lock.json` 中作者本机参考值存在差异，属正常编译器差异。`build.py` **默认不强制校验编译组件与作者参考哈希一致**（且接受任意自备 RSA-2048 密钥对；仅在传入 `--strict-component-hashes` 时才启用严格对照），只需保证原厂输入校验通过、编译无报错并通过本地 `e2fsck`/解密/CRC/自有公钥验签即可。
- 源码锁与版本身份：`sources.lock.json`（224 项）、`validation.lock.json`。
- 构建阶段：`01-components`（AP/CP/AVCAM/MPR）→ `02-af`（AI Auto + LA-EA5 AF）→ `03-waveform`（波形图 V2 + 信息与水平仪 + LENSWB + DCAL v2）→ `04-partitions` → `05-package`（`BODYDATA.DAT`）。

## 当前 4.83 核心功能与模块

1. **自定义滤镜与三光源（AP / CP）**
   - 30 槽自定义滤镜（AP + CP 全链路 1..30 槽，支持相机 + 录像叠标 `\ue662` 与 Fn 24 槽跨版本保持）。
   - FL2 / FL3（4.83 修复 4.78–4.82 中 AI Auto `cp_auto_trampoline` 覆盖 FL3 Profile 48 槽 `[6]` Gamma 表的问题：576B 完整表搬迁至 `SOUND` RX 尾区 `0x01a3adc0`，保留 `0x00befdbc=2`）、全 12 区域 GL 模板 R6 ST 三光源（B + A1 + A2）。
2. **扩展裁切比例与自定义音频（AP / AVCAM / MPR）**
   - 扩展纵横比及双格式（RAW / JPEG / HEIF）与 APS-C S 档精确裁切尺寸。
   - 异步 Start / Stop 音频与重启恢复（`r5sound_runtime.c`、`r5_shutter_scheduler.c`）。
3. **实时曝光波形图 V2 与信息与水平仪（`waveform/`）**
   - `waveform-display-v2`（ASP2 裁切测光桥接 + 竖拍方向同步）及「显示选项 → 信息与水平仪」开关（`mkey=0x446 / apid=0x081d`），开启后可在 LCD 与 EVF 的全部信息、无信息、直方图与波形图界面叠加显示电子水平仪（6 处 DISP 钩子）。
4. **AI Auto 主体识别与 A 口对焦（`af_port/`）**
   - 移植 A7CR 2.01 AI Auto 主体识别与 A 口 LA-EA5 / 副厂镜头 AF 兼容过滤解除。
5. **副厂矫正：分镜头白平衡校准（`ap/r5_lenswb.c`、`tools/lenswb-studio/`）**
   - 菜单位置：`镜头补偿 → 失真补偿下方 → 副厂矫正`（`0x638` / 行 ID `0x1680`）。
   - 冷启动从 SD 卡根目录导入 `LENSWB.BIN` 写入 eMMC，支持最多 10 支镜头按 EXIF 型号精确匹配、跨原厂镜头切换后自动恢复开启，未导入校准表时自动跳过空闲轮询。
6. **LCD 屏幕硬件校色 DCL2 v2（`ap/r5_dcal.c`、`common/r5_dcal_proto.h`、`waveform/`）**
   - 菜单位置：`设置 → 取景器/显示屏 → 屏幕校色`（`0x639`）。
   - 冷启动从 SD 卡根目录导入 800 字节 `DCL2` v2 格式 `DCAL.BIN` 写入 eMMC（0 字节文件清空复位，不兼容旧 712B v1），驱动 BIONZ XR VPH P1 硬件显示管线（6 处 VPH P1 钩子 `0x00bef1c8..0x00bef1f8`：Gain + 3×3 MTX2 + 49×3 Gamma + 32B 四象限 YCbCr 色度矩阵 + 1+8B 非线性增强器）及 ILI7807 MIPI DSI DCS `0x55` 控制；EVF 保持 100% 原厂直通。
