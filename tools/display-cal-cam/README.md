# DisplayCalCam — Sony ILCE-7RM5 (4.81+) 屏幕硬件校色套件

配合 Sony A7R5 4.81 固件的硬件显示校准管线（`VPH P1`：`Gain` + `MTX2` + 49 节点 `Gamma Scale`，配置文件 `DCAL.BIN`），使用 iPhone 主摄单帧纯线性 12-bit Bayer DNG 同时拍摄相机屏与参考屏（如 MacBook Pro），实现免校色仪的硬件级灰阶与白平衡标定。

## 目录结构

- `App/` + `DisplayCalCam.xcodeproj`：iOS 竖屏拍摄 App（3× 中心裁切、上下双屏虚线参考框、实时 18% 灰上下测光与 EV 差值提示、纯线性 Bayer DNG 输出）。
- `charts/`：
  - `DSC09001.JPG`：A7R5 机身原生可识别的 4:2:2 Baseline + Sony Exif/MPF 45 色块色卡（放入 SD 卡 `DCIM/100MSDCF/`，在机内回放打开）。
  - `mac_ref_chart_topright_1fifth.png`：Mac 全屏参考色卡（大黑边 + 右上角 1/5 尺寸，物理大小与 A7R5 3.2" LCD 匹配）。
  - `display_cal_chart_single_portrait.png`：原始 45 色块参考真值图（供 `solve_dcal.py` 读取精确色块坐标与 sRGB 真值）。
- `solver/`：
  - `dng_bayer_dec.c`：纯 C 12-bit Apple Lossless JPEG (`SOF3`) DNG 原始 Bayer 解码器。
  - `solve_dcal.py`：零第三方依赖的 Python 解算器，输入单张 DNG 自动输出 712 字节 `'DCL2'` `DCAL.BIN`。

## 使用步骤

1. **准备色卡**：把 `charts/DSC09001.JPG` 拷入相机 SD 卡并全屏回放；在 Mac 上关闭原彩显示（True Tone）与夜览，全屏打开 `charts/mac_ref_chart_topright_1fifth.png`。
2. **拍摄线性 DNG**：在 Xcode 中打开 `DisplayCalCam.xcodeproj` 运行到 iPhone，竖屏 3× 模式下将两块屏上下贴平对进虚线框，调至 `1/60s`、`ISO 50`（确保不弹高光过曝红条），拍 1 张 DNG 并隔空投送到 Mac。
3. **生成 `DCAL.BIN`**：
   ```bash
   python3 solver/solve_dcal.py ~/Downloads/DCAL_xxxx.dng ~/Downloads/DCAL.BIN --name R5_MAC_CAL
   ```
4. **上机生效**：将生成的 `DCAL.BIN` 拷入相机 SD 卡根目录，开机在 4.81 菜单中开启屏幕校准即可。
