# Sony A7R V 4.76：稳定版审计与加固候选

基于 `flicker-fix-473`（4.73）派生，以官方 R5 4.00 原始固件为唯一二进制输入，不以任何历史定制固件作为构建输入。

## 相对 4.73 的全部实证修复与清理

1. **自定义滤镜（CP）**
   - `cp/grid_owners.c`：修复 `replace()` 多核并发首次插槽时的重复槽位 TOCTOU 竞态（改为单次遍历 `find(addr, &empty)` + 单次 CAS 失败重查）。
   - `cp/grid_owners.c`：修复 `od_grid_forget_range()` 跳过 `BUSY` 瞬态槽位导致的野地址与代际引用泄漏。
   - `cp/grid_owners.h`：移除未使用的 `reserved` 字段（BSS 192 B → 128 B）。
   - `cp/control.h`、`cp/grid.c`：按官方 4.00 `0x2312f4..0x23134c` 语义将 `OD_STATE->grid_built` 扩展为 `[4][3]`（按 `camera` 与 `index = 0..2` 分别跟踪 3 块 1,620 B 缓冲区），补齐 `index < 3` 校验，并全面原子化读写与释放屏障。
   - `cp/receive.c`：精简与 AP `r5_filter_file.c` 重复的 `name_valid()` UTF-8 码点解码（保留非空、无控制字符、NUL 结尾、尾部清零及全部参数/CRC32 校验）；叠加 `aspect_resident.S` 与 `r5_sound_guard_hooks.S` 死代码清理，CP 常驻区占用降至 **7,952 / 8,064 B**（裕量 112 B）。
2. **扩展裁切比例（AP / AVCAM / MPR）**
   - `ap/shared/r5_aspect_persist.c`：修复 `r5_aspect_save()` 并发保存直接返回 `-7` 丢弃最新选择的隐患，改为原子暂存最新值由持锁线程补写落盘。
   - `ap/shared/r5_aspect_menu.c`：将 `initialized` 标志改为原子 acquire/release。
   - `ap/shared/ap_playback_zoom.S`：为 `aspect_playback_zoom_eligible` 入口增加 `cbz x0, .Lineligible` 空指针保护。
   - `build_support/nonfilter/source/avcam_heif.c`、`mpr_jpeg_metadata.c`、`mpr_raw_metadata.c` 与 `ap/shared/ap_playback_zoom.S`、`ap_still_size.S`、`ap_playback_badge.S`：统一补齐 APS-C S 档（`3120×2080`）对应的 4 组精确裁切尺寸（`3120×1928`、`3120×1304`、`2608×2080`、`3120×1688`）。
3. **自定义音频（AP）**
   - `ap/shared/r5sound_runtime.c`：`run.fault` 与 `run.token` 跨线程读写原子化；清理恒 0 死三目分支与重复 `r5ss_configure()`。
   - `ap/shared/r5sound_store.c`：`read_file()` / `remove_file()` 补齐 `d->api.error_number()` 空指针保护。
   - `ap/shared/r5_shutter_scheduler.c`：`r5ss_expose()` 对 `s->fault` 改为原子 acquire 加载。
   - `ap/shared/r5_shutter_ap.c`：删除未使用的死变量 `exposure_serial`。
4. **验证管线**
   - `run_checks.py`：纳入 CP 侧 `tests/generation.c` 与 `tests/submit.c`（ASan + UBSan）。
