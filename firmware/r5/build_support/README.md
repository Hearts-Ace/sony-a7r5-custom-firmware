# 4.85 构建与封装

全部入口使用官方 R5 4.00（及 A7CR 2.01 供体）固定输入，不依赖任何旧版定制二进制。构建只写新的本地目录，不访问相机、SD 或网络。详细操作与常见问题排查见 [docs/GUIDE.md](../../../docs/GUIDE.md)。

- `stock_inputs.py` 核验官方输入并应用基础配方；`ap/build_ap465.py` 与 `build_cp465.py` 编译本版 AP/CP 接线。
- `build_nonfilter.py` 从官方输入重建 AVCAM/MPR/70 项资源；`build_partitions.py` 集成四个分区（`nflasha3/5/8/15`）并执行只读 `e2fsck`。
- `package_firmware.py` 流式封装四个分区、`DmmCfg.bin` 及全 12 区域 GL 模板（R6 ST 三光源 + FL2/FL3 色彩参数），更新器与无关成员保持原字节；使用用户本机自备的 RSA-2048 密钥签名，完成后自动做 CRC、全量明文解密与公钥验签。
- `dependencies/baseline_recipes.json` 保留 FL2/FL3 及必要挂载布局（含 FL3 Profile 48 槽 `[6]` 576B Gamma 表搬迁至 `SOUND` RX 尾区 `0x01a3adc0`）。第三方来源约束见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)，保留辅助源码身份见 `provenance.json`。
