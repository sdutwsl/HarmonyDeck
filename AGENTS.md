# HarmonyDeck Agent Rules

## 图像与截图安全校验（防会话毒化）

- **严禁在未校验完整性前对生成的 PNG/JPEG 等图像文件调用 `read_file`**：向模型发送损坏或截断的图像（例如 `IDAT` 解压后字节数与 `IHDR` 宽高不匹配）会触发服务端 `INVALID_ARGUMENT (code 400): Unable to process input: the file or media data is empty, corrupted, or malformed`，并且由于坏图会被永久写入轨迹历史，将导致**整个会话不可逆卡死**。
- 抓帧/写图工具（如 `artifacts/wine-ohos/hd_compositor.c` 的 `--dump-ppm`）必须采用**先写临时文件再 `rename()` 原子替换**，避免读取进程在写入中途抓到截断帧。
- PPM 转 PNG 必须统一使用 `tools/steam-ohos/ppm_to_png.py`（或同等严格校验逻辑）：
  1. 转换前断言 `len(rgb) == width * height * 3`；
  2. 写出目标 PNG 使用临时文件 + 原子 `rename`；
  3. 写出后反向解析 `IHDR`/`IDAT`/`IEND`，校验每个 chunk 的 CRC32 且解压后的 `IDAT` 长度严格等于 `height * (1 + width * 3)`。
- 仅在校验脚本返回码为 `0` 后，才允许对输出 PNG 调用 `read_file`。
