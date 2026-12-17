# R5 4.78：AI Auto + A 口 AF、30 槽自定义滤镜与直方图水平线

4.78 是本仓库唯一构建版本。构建从官方 R5 4.00 与 A7CR 2.01 供体输入开始，基础配方和当前补丁均随源码提供。在 4.76 基础上集成 A7CR 2.01 AI Auto 主体识别与 A 口 LA-EA5 自动对焦、30 槽自定义滤镜（含 `\ue662` 相机+录像叠标与 Fn 24 槽跨版本保持）、全 12 区域 GL 模板 R6 ST 三光源（B+A1+A2）、实时曝光波形图 V2（迁至 `0x01af9000..0x01afb000`，统一早启加载器位于 `0x00108f20..0x00108fe8` 避开 Core 0 早启栈）及位于「显示选项 → 波形图显示」正下方的「直方图水平线」开关。纵横比与双格式存储继续采用参考 R5 的 `audit-fixes-20261123` 方案，保留自定义滤镜、FL2/FL3、快门声音、Fn、取景与回放功能。

从仓库根目录运行以下命令。使用 Python 3.9 或更新版本、Clang 和 e2fsck，并根据 [输入示例](inputs.example.json) 准备与 [输入锁](build_support/inputs.lock.json) 匹配的原厂资料、A7CR 2.01 供体与外部签名材料。构建输出须位于源码目录之外的新目录。

```sh
python3 -m pip install -r firmware/r5/requirements.txt
A7R5_TOOLBOX_CORE=/path/to/A7R5-Toolbox/core \
python3 -B firmware/r5/build.py \
  --inputs /absolute/inputs.local.json \
  --a7cr-dat /absolute/BODYDATA-a7cr.DAT \
  --donor-cache /absolute/a7cr_201_donor \
  --output /absolute/new-output \
  --stage all
```

[构建与封装说明](build_support/README.md)包含 `--stage components` 和可选的 `--reference-dat` 用法。正常构建直接生成 `package/BODYDATA.DAT`。源码、输入和组件由各自的锁文件核验。

离线回放、封包核验及独立重建见 [4.78 验证摘要](../../publication/4.78/validation.json)。离线回放未覆盖真实的显示时序和物理双卡。
