# DisplayCalCam — Sony A7R5 (ILCE-7RM5) 硬件屏幕贴屏校色套件（DCL3 v3）

基于 iPhone 5× 长焦线性 Bayer RAW（14-bit，4 帧连拍平均，AF 锁死 ∞）+ MacBook Pro 参考屏，直接标定 Sony A7R5 自定义固件的 BIONZ XR **VPH P1 硬件显示管线**，输出 **864 字节 `DCL3` v3** 格式 `DCAL.BIN`（**严格断代，不再兼容旧 800B `DCL2` v2 与 712B v1**）。

## 目录结构

- `App/` — **DisplayCalCam** iOS 贴屏测色仪 App（5× 长焦贴屏逐色 4 帧 RAW 均值采样 + 强制微距最近对焦放大镜模式，导出 `DCAL_CONTACT_V2` JSON）。
- `charts/mac_18_patches.html` — Mac 贴屏 / 镜头校准纯色图浏览器（支持全屏纯色与 18 色块切换，键盘左右键切换，`F` 全屏，`H` 隐藏 HUD）。
- `solver/solve_dcal.py` — 零依赖 Python 3 求解与验证脚本（严格 **DCL3 v3 864B**，内置实测非均匀硬件 Gamma 节点映射，支持 `--bypass-only` 纯硬件旁路文件生成、1 轮开环直出、闭环微调 `--refine`、完整/纯色度 `--verify` 与 `--inspect` 解码查看）。
- `solver/DCAL.BIN` — 定版 864 字节 `DCL3` v3 真实照片校色文件（`V3_PHOTO_FINAL`, `flags=0x895b`, `CRC32=0xaa8e0129`：关闭 VPH P1 片上 CABC + 旁路四象限色度矩阵/非线性增强器 + 锁定标准 BT.601 YCbCr→RGB + R3 广色域收缩 `MTX2` + R4 精修灰阶 Gamma；实机验收 11 项常规色 `ΔE₀₀ = 0.40`、浅肤色 `0.11`、75% 灰 `0.10`、白场 `0.43`、纯线性加性 `0.98–1.00`）。

## 已实证的 A7R5 硬件物理特性

1. **标准 RGB 三子像素条纹 + BIONZ XR VPH P1 片上硬件 CABC**：
   - 高倍微距实拍证实 A7R5 面板为标准 3 子像素 `RGB` 竖条纹（`1024 × 682 × 3 = 2,095,104 dots`，双畴 IPS，无物理 W 白子像素）。
   - ILI7807 MIPI DSI 初始化序列从不切换 Page 7，也从不使用 `DCS 0x55 (WRCABC)`；导致 20% 窗口实测中「纯白/纯黄灰底 18% vs 其他颜色灰底约 11.6%」动态亮度/对比度漂移的真正元凶是 **BIONZ XR VPH P1 片上硬件 CABC 引擎**（`0xf42a7200` b0 = `1`、`0xf42a7208` b0..2 = `7`、`0xf42a7208/7214` = `{0x00, 0x1f, 0x0a, 0x0a}`，由 `0x0052f8d0 → 0x00ba5e86 / 0x00ba5f68 / 0x00ba5f2e` 写入）。
   - `DCL3` v3 新增 6 处 VPH P1 钩子，支持通过 `DCAL.BIN` 直接旁路或自定义 VPH P1 CABC 主引擎（`DCAL_F_VPH_CABC_BYPASS` / `DCAL_F_VPH_CABC_CUSTOM`）、CABC 子块（`DCAL_F_VPH_CABC_SUB`）与输入级 YCbCr→RGB 矩阵（`DCAL_F_YCC2RGB_BT709` / `DCAL_F_YCC2RGB_CUSTOM`），同时严格不触碰 `0xf42a7218` b8/b12 背光使能位，且 EVF 保持 100% 原厂直通。
2. **非均匀 Gamma 节点映射**：`VPH P1` 的 49 节点 Gamma 表将 SDR `0..255` 非均匀映射到节点 **`0..40`**（`0/26/64/102/128/166/191/230/255 → 0/8/15/23/26.5/30/32.5/36/40`；节点 `41..48` 为 >100% HDR 余量，需与节点 `40` 保持齐平）。
3. **亮色解耦编码域 `MTX2`**：`MTX2` 工作在 `γ ≈ 2.2` 编码域；严格保持每行和为 `512` 可确保中性灰与白场零扰动，同时以正的非对角混色系数将偏宽的原生绿/红平稳收缩至 sRGB 参考色度。

## 使用流程

1. **先上机关闭片上 CABC 验证线性度**：
   ```bash
   # 生成纯线性旁路测试文件（关闭 VPH P1 CABC + 旁路 Chroma4Q/Enh8 + 锁定标准 BT.601 YCC2RGB）
   python3 solver/solve_dcal.py --bypass-only --bypass-all --name V3_BYP_601 -o DCAL.BIN
   ```
   将 `DCAL.BIN` 放入 SD 卡根目录冷启动（旧 eMMC 中的 `DCL2` v2 会自动失效并被覆盖），切换菜单「屏幕校色 开/关」即可实时对比 20% 色块周围 18% 灰底亮度是否完全恒定。
2. **在 CABC 关闭状态下重新贴屏采集 18 色块并求解**：
   ```bash
   # 第 1 轮（开环直出，同时保持全部硬件旁路）
   python3 solver/solve_dcal.py DCAL_CONTACT_uncal.json -o DCAL.BIN --bypass-all

   # 验证完整 ΔE00 与纯色度 ΔE00 / Δu'v'
   python3 solver/solve_dcal.py DCAL_CONTACT_after.json --verify

   # 可选第 2 轮闭环微调（自动继承所有 DCL3 v3 标志与寄存器参数）
   python3 solver/solve_dcal.py DCAL_CONTACT_after.json --refine DCAL.BIN -o DCAL_v2.BIN

   # 查看任意 DCL3 v3 DCAL.BIN 完整寄存器配置
   python3 solver/solve_dcal.py --inspect DCAL.BIN
   ```
3. **高级自定义寄存器参数（用于实验微调）**：
   - `--vph-cabc-en {0,1}` / `--vph-cabc-mode 0..7` / `--vph-cabc-p4 a,b,c,d`
   - `--vph-cabc-sub-en {0,1}` / `--vph-cabc-sub-thr 0..511` / `--vph-cabc-sub-p4 a,b,c,d`
   - `--bypass-ycc2rgb-bt709` 或 `--ycc2rgb m0,...,m8`
   - `--bypass-chroma4q` / `--bypass-enh8` / `--dsi-wrcabc 0x00`
