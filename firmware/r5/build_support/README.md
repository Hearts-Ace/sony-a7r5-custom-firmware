# 4.83 构建与封装

全部入口使用官方 R5 4.00（及 A7CR 2.01 供体）固定输入。本版保留 SD 整包导入 eMMC（30 槽）、平时切换只读一款，取景/拍摄各原厂任务引用决定旧参数保留多久。构建只写新的本地目录，不访问相机、SD 或网络。

- `stock_inputs.py` 核验官方输入并应用声明的基础配方；`ap/build_ap465.py` 与 `build_cp465.py` 直接编译本版接线。上一版本的自定义二进制不参与构建。
- `build_nonfilter.py` 从官方输入重建 AVCAM/MPR/70 项资源，并核验固定身份。`build_partitions.py` 集成四个分区，对其它文件与目录作范围检查并执行只读 e2fsck。
- `package_firmware.py` 验证原厂 TAR 的流式覆盖，封装四个分区（`nflasha3/5/8/15` + `part_image.sum`）、`DmmCfg.bin`（`appli.sum`）以及全 12 区域 GL 模板（R6 ST 三光源 + FL2/FL3 色彩参数，`backup.sum`）；更新器及其它无关成员保持原字节。

正式封装读取 `validation.lock.json` 与 `sources.lock.json`。`validation.lock.json` 中记录的组件散列仅为作者本机参考值，**`build.py` 与 `package_firmware.py` 默认不强制要求编译产物 SHA256 与作者参考值一致**（仅在显式传入 `--strict-component-hashes` 时才启用严格对照）；在 Windows / Linux 或不同 `clang` 版本下构建产生的字节差异属正常现象，不应据此误判为源码缺失或缺少依赖。

安装包可明确标为 `unverified_candidate`：只需保证原厂输入校验通过、编译阶段无报错，并完成本地分区、`e2fsck`、CRC 与用户自有密钥的签名校验即可。

顶层 `../build.py --stage all` 会跑主机测试、组件构建、范围审计，并在 `package/BODYDATA.DAT` 输出加密签名包；签名、篡改拒绝、CRC、全部块及全量明文分别核验。签名使用用户**本地自建（或自有）的 0600 RSA 私钥**与对应公钥，**无需获取作者的公钥或私钥**。源码包不含本机路径或任何个人私钥。

`dependencies/baseline_recipes.json` 保留 FL2/FL3 及必要挂载布局，从官方 CP 派生时 Gamma 表迁至 `0x107e968`，路由迁至 `0x107eefc`；4.83 将 FL3 Profile 48 槽 `[6]` 的 576B 完整 Gamma 表由 `0x00befdc0` 无损搬迁至 `SOUND` 常驻 RX 页尾部 `0x01a3adc0`（由 `r5_sound_page.S` 自动做运行时 CRC32 校验），避免与 `af_port` 的 `cp_auto_trampoline`（`0x00befe9c..0x00beffe8`）冲突。自定义参数接管不属于基础配方，直接由本版 CP 源链接。`cp_aux/` 保留声音和比例，`lib/`/`vendor/` 仅供主机构建。第三方来源约束见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)，保留辅助源码身份见 `provenance.json`。
