# 补充方案：为已使用 a7r5-rea 破解的 R5 打包 4.85

未破解机身请直接看 **[中文一站式构建与魔改线刷写指南](../docs/GUIDE.md)**。本目录仅面向**已经用 `a7r5-rea` 破解并保留本机原有密钥**的用户，复制下方提示词交给本地 AI 编程助手即可完成 4.85 离线构建与验签。

```text
请为我已通过 Liwenru88/a7r5-rea 破解的 Sony ILCE-7RM5（A7R V / R5），复用我本机现有的公钥、私钥和相机信任体系，本地构建并封装 Hearts-Ace/sony-a7r5-custom-firmware 的 4.85 完整固件。

项目地址：https://github.com/Hearts-Ace/sony-a7r5-custom-firmware
我的现有破解环境：https://github.com/Liwenru88/a7r5-rea

本次只做本地离线构建、封装和验证，不连接或刷写相机：

1. 获取本项目 4.85 源码，先阅读 docs/GUIDE.md、firmware/r5/README.md 和 firmware/r5/inputs.example.json。构建入口为 firmware/r5/build.py。

2. 定位我本机 a7r5-rea 环境里这台相机实际使用的公钥和私钥（私钥仅由签名脚本本机读取，不输出、不上传、不提交 Git）。若为全新密钥对，可按 docs/GUIDE.md 本地用 openssl 生成。

3. 配置本地私有 inputs.json（填入官方 R5 4.00 原厂输入与本机密钥路径，sony_public_key 可省略），并准备官方 A7CR 2.01 原厂升级包作为供体输入（--a7cr-dat / --donor-cache）。

4. 在本机安装 clang、e2fsck 与 firmware/r5/requirements.txt Python 依赖，在独立的新输出目录运行 firmware/r5/build.py --stage all，完整保留 4.85 全部功能（ADAM AI KP14/15 眼部补救与仿射修正、AI Auto 与 A 口对焦、30 槽自定义滤镜、FL2/FL3、扩展纵横比与双格式裁切、声音、实时波形图 V2 960 槽、信息与水平仪、副厂矫正 LENSWB、LCD 校色 DCAL v2）。

5. 构建脚本原生支持本机自备密钥与跨平台编译，无需修改源码绕过校验。完成后确认编译无报错，并通过本地 e2fsck、CRC、全量明文解密与我的公钥独立验签，报告最终 BODYDATA.DAT 路径、大小、SHA256 与衔接现有 a7r5-rea 安装的步骤。

6. 另行离线准备“安装后通过现有 USB 工作台检查/补写 FL2/FL3 六槽”的操作步骤（仅在六项为 00 时补写为 0A/0B：current 02CF0B69/02CF0B6F、still 02CF0B93/02CF0B95、movie 02CF0B97/02CF0B99；写前新读当前机身并备份、写后回读并验证 BK4 校验，重启后再次只读确认；绝不照搬普通 USB 到 fastboot 或用其他机身镜像覆盖）。

缺少必要原厂文件或本机密钥时直接指出缺失项，不编造命令。
```
