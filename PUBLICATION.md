# 当前发布范围：R5 4.85 候选

当前固件发布包含 4.85 源码、构建配方、离线严格组件哈希验证摘要（含 A7CR/FX2 ADAM AI 眼部补救与仿射修正、Aspect/Filter 菜单行 ID 冲突修复、波形图 Plan-B 960 槽降载、DCAL seqlock/DSI 哨兵与全钩子 `evf_active` 修复及 4.83 FL3 Gamma 表搬迁修复），副厂镜头 MF 贴屏白平衡校准工具与实测校准文件（`lenswb/`、`tools/lenswb-studio/`），以及 LCD 屏幕硬件校色套件（`tools/display-cal-cam/`，800B DCL2 v2）。固件 DAT 在本地构建。

firmware/r5/ 为完整开源固件源码，唯一 build.py 入口，基础配方全部包含在 build_support 中。构建仅需用户自备原厂 R5 4.00 与 A7CR 2.01 升级包作为输入，并使用**用户本地自行生成（或自有）的 RSA 密钥对**进行签名，**无需向作者获取公钥或私钥**，也不依赖任何私有研究目录或旧版产物。不同平台（如 Windows 与 macOS）或不同版本 `clang` 编译出的产物哈希允许存在差异，不要求与 `publication/` 中作者本机的编译产物哈希严格一致。

`lenswb/` 包含已实机验证的唯卓仕 35mm F1.2 LAB（`Viltrox AF 35/1.2 LAB FE`，`R_Q8=253 / B_Q8=265`，CRC32 `0x25951591`）校准文件 `LENSWB.BIN`；配套跨平台免安装离线 MF 贴屏校准工具（内置 5 色全屏纯色卡）位于 `tools/lenswb-studio/LensWB-Studio.html`（已移除旧 4 块打印色卡与 Python CLI 工具）。`tools/display-cal-cam/` 包含适配 4.85（4.82+）的 800 字节 DCL2 v2 求解器 `solver/solve_dcal.py`、校色文件 `solver/DCAL.BIN` 及贴屏纯色图 `charts/mac_18_patches.html`。

tools/r5-slots/为本次实测六槽入口的公开路径适配，支持只读和六槽解放；只能基于当前机身新读设置，不能拿历史整镜像覆盖其他机身。原本机执行及独立完整回读已通过，公开适配没有新增设备执行。引导包、同机参照与外部协议资料按工具配置自备。

sounds/包含10份R5S、两份既有格式校验JSON、转换记录和下载ZIP：YAOYAO、YEAH及2026-11-04转换交付的8份。新增8份按用户要求直接复制，未重新转换或校验。电脑转换器仍在tools/r5-sound/。原始WAV、设备音频日志、原厂声音资源不上传。

原厂固件二进制、机身备份与作者个人私钥不随公开源码分发（请使用自备原厂升级包与自建密钥对）。本项目以魔改线方案为主，不再提供macOS刷写工作台；原R5FlashWorkbench目录仅保留面向已使用a7r5-rea破解机器的补充打包提示词。色彩拟合训练台等离线研究工具与固件构建无关，不在此仓库发布。

离线原指令回放含OS/硬件端点夹具，不能当作完整WBI或扬声器验收；新槽工具适配的离线校验不能代替机身执行。源码发布不触发任何相机操作。
