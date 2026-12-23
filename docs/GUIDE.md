# R5 4.85 一站式构建与刷写指南

本指南整理了从零准备环境、本地构建 `BODYDATA.DAT` 到魔改线刷写与六槽补写的完整步骤，涵盖最常见的卡点与排查方法。

---

## 第一步：选择适合你的路线

| 你的相机当前状态 | 推荐路线 |
|---|---|
| **官方原厂系统（未破解）** | **方案 A：RP2040 魔改线完整方案**（本文下方全流程） |
| **已经用 `Liwenru88/a7r5-rea` 破解过** | **方案 B：[已破解机身补充打包提示词](../R5FlashWorkbench/README.md)**（复用你本机已有密钥，无需重走魔改线信任配置） |

---

## 第二步：准备本地构建环境与材料

### 1. 安装基础工具链

- **macOS**：
  ```sh
  xcode-select --install          # 提供 clang
  brew install e2fsprogs          # 提供 e2fsck（如 PATH 找不到，可用 /opt/homebrew/opt/e2fsprogs/sbin/e2fsck）
  ```
- **Linux / Windows（推荐 WSL2 Ubuntu）**：
  ```sh
  sudo apt update && sudo apt install -y clang e2fsprogs python3 python3-venv openssl
  ```

### 2. 安装 Python 依赖（建议使用虚拟环境）

```sh
python3 -m venv .venv
source .venv/bin/activate
python3 -m pip install -r firmware/r5/requirements.txt
```

### 3. 准备所需外部文件（均在本地准备，仓库不分发原厂固件）

| 材料 | 说明 |
|---|---|
| **官方 R5 4.00 升级包** | 原厂 `BODYDATA.DAT`（754,525,608 B），以及由它解包出的 `firmware.fdat`、`firmware.tar`、`updater.img`、`appFw.so`、`cpapp-b.bin`、`nflasha5/8/15` |
| **官方 A7CR 2.01 升级包** | 原厂 `BODYDATA.DAT`（用于提取 AI Auto 与 A 口对焦供体，首次构建会自动缓存） |
| **A7R5-Toolbox** | 克隆 [Aestate/A7R5-Toolbox](https://github.com/Aestate/A7R5-Toolbox)，并设置环境变量 `A7R5_TOOLBOX_CORE=/你的路径/A7R5-Toolbox` |
| **本机自建 RSA-2048 签名密钥对** | 下面一条命令即可生成（已用 `a7r5-rea` 破解的用户直接复用本机原有密钥即可，**无需向任何人获取密钥**） |

生成一对新的签名密钥（放在仓库外的私密目录，切勿提交到 Git）：

```sh
mkdir -p ~/r5-keys
openssl genrsa -out ~/r5-keys/private.pem 2048
openssl rsa -in ~/r5-keys/private.pem -pubout -out ~/r5-keys/public.pem
chmod 600 ~/r5-keys/private.pem
```

### 4. 填写 `inputs.json` 并运行构建

复制 `firmware/r5/inputs.example.json` 到仓库外（例如 `~/r5-keys/inputs.json`），把路径改为你本机的真实路径（其中 `sony_public_key` 可省略）。然后运行：

```sh
A7R5_TOOLBOX_CORE=/你的路径/A7R5-Toolbox \
python3 firmware/r5/build.py \
  --inputs ~/r5-keys/inputs.json \
  --a7cr-dat /你的路径/A7CR_2.01_BODYDATA.DAT \
  --donor-cache ~/r5-donor-cache \
  --output ~/r5-4.85-out \
  --stage all
```

构建脚本会自动完成主机自检、编译、分区检查（`e2fsck`）、封装、解密校验和自有公钥验签。只要运行成功且退出码为 `0`，即可在 `~/r5-4.85-out/package/BODYDATA.DAT` 拿到可用的固件包。

---

## 第三步：方案 A — RP2040 魔改线刷写与六槽补写流程

### 1. 硬件清单
- **微雪 Waveshare RP2040 Zero** 开发板一块
- **Sony Multi 接口引出线**（必须引出 **RX、TX、RESET、GND** 四个信号；普通 4 芯 USB 线无法使用）
- 连接电脑与板子、相机的 USB 数据线

### 2. 接线对照（切勿按线色盲接，勿将信号脚接 5 V）

| RP2040 Zero 引脚 | 相机 Multi 接口信号 |
|---|---|
| **GP28** | RX |
| **GP29** | TX |
| **GP27** | RESET |
| **GND** | GND |

请对照 [Multi 接口引脚图](https://github.com/DavidBuchanan314/ILCE-7M4-RE/blob/main/images/multi_pinout.png) 焊接并用万用表测通断防短路（可找手机维修店代焊）。

### 3. 给 RP2040 Zero 刷入桥接固件
1. 下载已验证的 [uart_boot.uf2](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware/raw/refs/heads/main/tools/rp2040-bridge/uart_boot.uf2)（RP2040 Zero / `OPEN_DRAIN` 版本）。
2. 按住板子上的 **BOOT / BOOTSEL** 键插入电脑，出现 `RPI-RP2` U 盘。
3. 把 `uart_boot.uf2` 拖进 `RPI-RP2`，板子会自动重启完成刷入。

### 4. 执行顺序（强烈建议交给具备本地终端的 AI 编程助手逐步核对执行）

严格按以下 5 步顺序执行，**不可跳步**：

1. **首次完整备份**：通过魔改线完整备份当前机身原始分区与设置，永久只读留存。
2. **写入信任公钥**：通过魔改线将你自己的 `public.pem` 部署到本机更新器信任区。
3. **SD 卡升级 4.85**：将构建好的 `BODYDATA.DAT` 放入 SD 卡根目录，在相机菜单执行常规固件升级。
4. **魔改线检查并补写 FL2/FL3 六槽**：参考 [tools/r5-slots/README.md](../tools/r5-slots/README.md)，对本机**新读取**的 `nflasha2` 检查六个 FL2/FL3 槽位，若为 `00` 则补写为 `0A/0B` 并完整回读核验（禁止拿别人或历史备份覆盖当前机身）。
5. **重启并实机验收**：正常重启，测试 FL2/FL3 拍摄、自定义滤镜、波形图、扩展纵横比及对焦功能。

如果你使用本地 AI 编程助手，可直接复制以下提示词：

```text
请克隆并阅读 https://github.com/Hearts-Ace/sony-a7r5-custom-firmware 的 README.md、docs/GUIDE.md 和 tools/r5-slots/README.md。
按 RP2040 魔改线流程协助我完成 A7R5 的 4.85 固件部署：
1) 先做并核验当前机身的完整原始备份（永久保留、不修改）；
2) 部署我本机自建的签名公钥信任；
3) 引导我用 SD 卡安装本地构建好的 4.85 BODYDATA.DAT；
4) 升级后重新读取当前机身 nflasha2，检查并在需要时补写 FL2/FL3 六槽（仅改 00 -> 0A/0B，写前核对、写后完整回读）；
5) 绝不使用其他相机镜像覆盖本机，缺少外部工具或输入文件时明确告诉我，不编造命令。
```

---

## 第四步：常见问题自助排查（FAQ）

| 报错 / 现象 | 原因与解决方法 |
|---|---|
| **`ModuleNotFoundError: No module named 'elftools'` 或 `'Crypto'`** | 没有激活虚拟环境或依赖未装全。运行 `pip install -r firmware/r5/requirements.txt`；若提示缺 `Crypto`，补装 `pip install pycryptodome`。 |
| **`clang` 或 `e2fsck` 找不到** | macOS 运行 `xcode-select --install` 和 `brew install e2fsprogs`（可通过 `--e2fsck /opt/homebrew/opt/e2fsprogs/sbin/e2fsck` 指定路径）；Linux/WSL2 安装 `clang e2fsprogs`。 |
| **`Signing private key must have mode 0600`** | macOS/Linux 要求私钥权限严格为 `600`，执行 `chmod 600 /你的私钥路径`。 |
| **找不到 `r5core` / `A7R5-Toolbox`** | 先克隆 [Aestate/A7R5-Toolbox](https://github.com/Aestate/A7R5-Toolbox)，并在命令前加上 `A7R5_TOOLBOX_CORE=/你的路径/A7R5-Toolbox`。 |
| **提示 `Wrong or unavailable immutable input`** | `inputs.json` 中对应路径不存在或不是官方 R5 4.00 原厂文件。检查路径拼写，确认输入来自官方 R5 4.00（不是其他版本或历史魔改包）。 |
| **需要向作者要公钥/私钥吗？** | **不需要。** 自己用 `openssl` 生成一对即可；已用 `a7r5-rea` 破解的机器直接用自己电脑上原有的那对。 |
| **刷完 4.85 后选 FL2/FL3 拍出来还是 ST** | 机身设置分区 `nflasha2` 里的六个 FL2/FL3 槽位仍为 `00`。按 [tools/r5-slots/README.md](../tools/r5-slots/README.md) 做一次六槽检查/补写即可。 |
| **怎么导入滤镜 / 副厂镜头白平衡 / LCD 校色？** | 将对应文件放入 SD 卡根目录后**冷启动开机**即可自动导入机身 eMMC：`R5FILTER.BIN`（滤镜）、`LENSWB.BIN`（见 [lenswb/README.md](../lenswb/README.md)）、`DCAL.BIN`（800B v2，见 [tools/display-cal-cam/README.md](../tools/display-cal-cam/README.md)）。 |
