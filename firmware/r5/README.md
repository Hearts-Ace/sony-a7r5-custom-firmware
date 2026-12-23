# Sony A7R V 4.85：完整源码与唯一构建入口

以官方 R5 4.00 原始固件（及 A7CR 2.01 供体输入）为唯一二进制输入，不以任何历史定制固件作为构建输入。完整环境准备、密钥生成与报错排查请直接查看 **[中文一站式构建与刷写指南](../../docs/GUIDE.md)**。

## 唯一构建入口

```sh
python3 -m pip install -r firmware/r5/requirements.txt
python3 firmware/r5/build.py \
  --inputs /path/to/inputs.json \
  --a7cr-dat /path/to/A7CR_2.01_BODYDATA.DAT \
  --donor-cache /path/to/donor-cache \
  --output /path/to/new-output \
  --stage all
```

- **构建所需外部材料**：官方 R5 4.00 / A7CR 2.01 升级包、`clang`、`e2fsck`、Python 依赖，以及用户本机自建（或已有）的 RSA-2048 签名密钥对（`inputs.json` 中 `sony_public_key` 可省略）。
- **源码锁与构建阶段**：`sources.lock.json`（227 项）、`validation.lock.json`；阶段依次为 `00-host-checks` → `01-ap` → `02-cp` → `02b-waveform-v2` → `02c-af-port` → `03-retained-features` → `04-partitions` → `05-package`（`BODYDATA.DAT`）。

## 当前 4.85 核心功能与模块

1. **自定义滤镜与三光源（AP / CP）**
   - 30 槽自定义滤镜（AP + CP 全链路 1..30 槽，支持相机 + 录像叠标 `\ue662` 与 Fn 24 槽跨版本保持）。
   - FL2 / FL3（含 FL3 Profile 48 槽 `[6]` 576B Gamma 表搬迁至 `SOUND` RX 尾区 `0x01a3adc0` 修复）、全 12 区域 GL 模板 R6 ST 三光源（B + A1 + A2）。
2. **扩展裁切比例与自定义音频（AP / AVCAM / MPR）**
   - 扩展纵横比（65:24 / 2.39:1 / 5:4 / 4:5，4.85 将行 ID 迁至 `0x1684` 修复与滤镜菜单 `0x1660` 冲突）、双格式（RAW / JPEG / HEIF）与 APS-C S 档精确裁切尺寸。
   - 异步 Start / Stop 音频与重启恢复（`r5sound_runtime.c`、`r5_shutter_scheduler.c`）。
3. **实时曝光波形图 V2 与信息与水平仪（`waveform/`）**
   - 4.85 Plan-B 轻量化渲染（45 bins / 960 Sprite 槽 / 5×2 调色板 / AP 隔帧渲染 / 波形关闭时 CP 恢复原厂直通 / 指数退避重同步）、竖拍方向同步及「显示选项 → 信息与水平仪」开关（LCD + EVF 6 处 DISP 钩子）。
4. **AI Auto 主体识别、ADAM AI 升级与 A 口对焦（`af_port/`）**
   - 移植 A7CR 2.01 AI Auto 主体识别与 A 口 LA-EA5 / 副厂镜头 AF 兼容过滤解除；4.85 新增 A7CR/FX2 ADAM 运行时升级（颈部遮挡 KP 14/15 眼部补救 + 候选框仿射裁剪缩放修正）。
5. **副厂矫正：分镜头白平衡校准（`ap/r5_lenswb.c`、`tools/lenswb-studio/`）**
   - 菜单位置：`镜头补偿 → 失真补偿下方 → 副厂矫正`（`0x638` / 行 ID `0x1680`）；SD 卡根目录冷启动导入 `LENSWB.BIN`，支持热唤醒快速同步与跨原厂镜头切换自动恢复。
6. **LCD 屏幕硬件校色 DCL3 v3（`ap/r5_dcal.c`、`common/r5_dcal_proto.h`、`waveform/`）**
   - 菜单位置：`设置 → 取景器/显示屏 → 屏幕校色`（`0x639` / 行 ID `0x1682`）；冷启动导入 864B `DCL3` v3 `DCAL.BIN`（严格断代，不再兼容旧 800B `DCL2` v2，与 eMMC 相同则保留菜单开关），CP 侧部署 12 处 VPH P1 硬件钩子（在原有 Gain/MTX2/Gamma/Chroma4Q/Enh8 基础上新增片上 CABC 主引擎 `0x0052fb70..82`、CABC 子块 `0x00ba0bb0/d4` 与 YCbCr→RGB `0x005312e2`），统一采用 seqlock 快照与 12 钩子对称 `evf_active` 追踪，EVF 保持 100% 原厂直通。
