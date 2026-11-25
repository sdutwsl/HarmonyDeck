# HarmonyDeck 迁移计划（第二版 · 2026-11-23）

> **目标**：把 DroidDeck 的核心能力带到原生鸿蒙 PC（华为 MateBook Pro HAD-W32，HarmonyOS API 24，麒麟 X90），支持 Steam 登录、浏览库和下载安装、Windows x86-64 游戏启动与退出、基础运行状态管理，以及画面、音频、键鼠和手柄。
> **方向（用户定）**：**迁移 DroidDeck**，WineHua 作参考。
> **当前进度**　M1、M2、M3 全部 4 个阶段已通过真机验证；**M4 原生 ARM64 Steam 核心链路已打通**：Valve 原生 ARM64 Linux Steam（`steamrtarm64/steam` + `steamwebhelper` CEF）已在 MateBook Pro 上经轻量化 ARM64 glibc sysroot + `libohos_steam_preload.so` + `Xwayland` + `hd_compositor` 成功运行并渲染 1280×720 Big Picture（`-gamepadui`）在线扫码登录页；画面通过 TCP `8345` 实时推送至 HarmonyDeck HAP `<XComponent>` 真机屏幕上显，鼠标/触控/键盘事件通过 TCP `8346` + `wl_seat`/`XKB_V1` 交互式注入验证通过（实测向 Steam 登录框实时点击并键入账号与密码）；自定义兼容工具 `harmonydeck_proton` 已被 Steam 正式识别并设为 AppID 0 默认工具，且从 glibc+preload 污染环境经 `harmonydeck-proton/proton waitforexitandrun` 拉起 musl `FEX` + x86_64 Wine 9.0 + DXVK + Venus + OHAudio 运行 3D 立方体实测返回 42。待用户扫码登录后继续完成真机 Steam 库浏览与库内游戏启动验收。

---

## 一、结论摘要（一屏）

- ✅ **设备/工具链/签名/构建/部署/日志** 全通，`tools/deploy.sh` 一键 构建→签名→安装→启动。
- **HAP 内 JIT 的参考实现**　WineHua 记录了带 `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY` 的应用中匿名可执行内存测试通过。HarmonyDeck 当前调试 profile 缺少该 ACL，探针测试失败。取得相应 profile 后需重新验证。
- **FEX 真机翻译执行**　`FEX` 和 `FEXServer` 使用鸿蒙 musl，已从干净源码构建并通过 HiShell 域中的静态 x86-64 冒烟测试。FEXServer 的 socket 和锁文件使用 HiShell 应用私有目录。
- ⛔ **proot 用不了**（ptrace 在 HAP 与 shell 域均被禁）——但 **FEX 不需要 proot**（自带 RootFS 重定向），所以不是问题。
- ⚠️ **GPU 无 BC 纹理压缩**：DXVK/VKD3D 需 BCn 转码（已知可解）。
- 🔧 **DroidDeck 的运行时适配**：Steam 客户端本体采用 Valve 官方原生 ARM64 Linux Steam（`steamrtarm64/steam` + `steamwebhelper`），通过轻量 ARM64 glibc sysroot 在麒麟 X90 原生执行（避免仿真开销，保证 UI 与下载性能）；启动 Windows 游戏时通过 Steam Compatibility Tool 触发 FEX + Wine 9.0 + DXVK 翻译执行；系统级集成借鉴 WineHua 机制（NCP broker、musl 原生服务、代码页匿名化、内嵌 Wayland、OHAudio）。上层（启动器 UX + Steam 会话）迁移 DroidDeck。

---

## 二、已验证（实测证据）

### 设备（HAD-W32）
- HarmonyOS `OpenHarmony-6.1.1.135`，API 24，HongMeng Kernel 1.12.0，aarch64，deviceType `2in1`，4KB 页，12 核，~31GB RAM，`/data/storage/el2/base`（f2fs）剩 614GB。
- GPU **Maleoon 916**，Vulkan 1.2，**无 BC 压缩**（BC7=0），`/dev/dri` 无、GPU 节点 `/dev/hvgr0`。
- 访问：`ssh ohos@matebook -p 8022`（HiShell 应用域）、`hdc`（经 `~/apps/HW/eztest-harmony.env`）。

### 执行模型（鸿蒙 XPM 代码完整性）
| 能力 | HarmonyDeck 探针 HAP（现有调试 profile） | HiShell shell 域 |
| --- | --- | --- |
| 匿名 RWX / `mprotect` RW→RX | 失败（EINVAL）。WineHua 带 ACL 的 HAP 报告通过 | ✅ |
| 探针投放的自签名 ELF 执行 / `dlopen` | 失败（分别为 EPERM / EINVAL） | 自签名 ELF 已执行 |
| 文件映射 `PROT_EXEC` | ⛔ EACCES（需代码页匿名化） | ⛔ |
| ptrace / proot | ⛔ | ⛔ |
| `MAP_FIXED_NOREPLACE` | ⛔ 内核未实现 | ⛔ |

### FEX 与 Wine 真机验证（`artifacts/fex-ohos/`、`artifacts/wine-ohos/`、`patches/fex/`）
- **静态 ELF 翻译（M1）**：三次独立启动均由 FEX 自动拉起 FEXServer，`FEX ./fexhello` 输出 `FEX-OK: x86_64 translated on HarmonyOS` 并返回 `42`。补丁解决了 39 位 VA 探测、`MAP_FIXED_NOREPLACE` 替代实现及 musl 递归写锁。
- **动态 ELF 与 RootFS 路径遍历（M2 阶段 1）**：FEX 通过组件逐级 openat（`OpenInRootFS`）解决客户机符号链接与绝对路径重定向，成功加载 glibc 加载器 `ld-linux-x86-64.so.2` 和 `libc.so.6`，运行动态 ELF `elfhello` 打印 `FEX-GLIBC-OK: x86_64 glibc on HarmonyOS` 并返回 `42`。
- **Wine 64 位控制台执行（M2 阶段 1）**：Wine 9.0 在 HAD-W32 HiShell 域经 FEX 运行，成功生成 prefix 配置、启动 `wineserver` 并执行 x86-64 控制台程序 `pehello.exe`，输出 `FEX-WINE-OK: Windows x86_64 on HarmonyOS` 并返回 `42`。
  - **TMPDIR free 崩溃规避**：Ubuntu Wine 补丁将 `secure_getenv("TMPDIR")` 指针直接 `free()` 导致崩溃，通过 `wine-tmpdir-probe.so` 拦截 `secure_getenv` 返回 `strdup` 解决。
  - **39 位用户虚拟地址上限**：FEX `GuestMmap` 在请求地址越界（超出 `1ULL << GetHostVABits()`）时返回 `-ENOMEM`，促使 Wine 自动把 `address_space_limit` 限制在 39 位，无需重编译 Wine。
  - **动态运行时补齐**：补齐 `libgcc_s.so.1`、`libm.so.6`、`libpthread.so.0`、`libdl.so.2`、`librt.so.1`。复现说明见 `artifacts/wine-ohos/README.md`。

### Direct3D 11 与 DXVK 渲染上屏真机验证（`artifacts/wine-ohos/`）
- **DXVK + Venus + Maleoon 916 管线跑通（M3 阶段 1）**：
  - **组件架构**：FEX (arm64 musl) 翻译执行 x86_64 Wine 9.0 -> 载入 WineHua 版 DXVK 2.3 (`d3d11.dll`, `dxgi.dll`) -> 经 `winewayland.drv` 创建 Vulkan Wayland 表面 -> 调用 Mesa Venus (`libvulkan_virtio.so`) -> 通过 Unix Domain Socket (`vtest.sock`) 连通宿主 `virgl_test_server` -> 调度鸿蒙原生 Maleoon 916 Vulkan ICD (`/system/lib64/libvulkan.so`)。
  - **Venus Guest 内存反馈死锁根治**：定位 Mesa Venus 默认开启异步共享内存 feedback buffer 导致 `vn_WaitForFences` 卡死在 `iter at 1024/2048`；经反编译分析确认控制位由 `VN_PERF`（而非 `VN_DEBUG`）解析。设置 `VN_PERF=no_fence_feedback,no_semaphore_feedback,no_async_queue_submit,no_cmd_batching` 强制启用同步轮询，彻底解决 Fence 等待死锁。
  - **D3D11 窗口化 SwapChain 与呈现**：Win32 窗口化测试程序 `pe_d3d11_hello.exe` 成功创建设备与 SwapChain（FeatureLevel `0xb000`），识别 GPU 适配器为 `Virtio-GPU Venus (Maleoon 916)`（Vendor: `0x19e5`, Device: `0x10011000`）；连续呈现 20 帧清屏画面（清屏色翡翠绿 `RGBA = 0.0, 0.8, 0.2, 1.0`）；原生 Wayland 合成器 `hd_compositor` 稳定接收 22 个 Wayland SHM 缓冲帧，完美捕获导出 `artifacts/wine-ohos/d3d11_rendered_frame.png`（632x446），100% 像素（281,872 像素）颜色完全一致；进程干净退出。
- **3D 图元光栅化与 HLSL 着色器编译（M3 阶段 2）**：
  - **着色器动态编译**：通过 Wine 内置 `d3dcompiler_47.dll` 成功在客户机调用 `D3DCompile` 将 HLSL SM 4.0 编译为 DXBC 字节码（VS 932 字节，PS 348 字节）。
  - **DXVK SPIR-V 转译与 Maleoon 916 管线生成**：DXVK 自动将 DXBC 转换为 Vulkan 1.2 SPIR-V（`VS_1e03fc5ca98002fe9bfb78b2975841eea9818a25.spv`、`FS_77b088ae32c516c44d47c90b5c6a3cb60a546daf.spv`），并通过 Mesa Venus 在宿主 Maleoon 916 驱动上成功调用 `vkCreateGraphicsPipelines` 构建 2-stage 图形管线。
  - **3D 几何光栅化与色彩插值**：`pe_d3d11_triangle.exe` 绘制 RGB 3D 三角形（顶角纯红、右下纯绿、左下纯蓝），呈现至 `hd_compositor` 导出 `d3d11_triangle_rgb.png`（632x446）；实测三角形成像区包含 50,814 个像素（占全屏 18.03%，与理论几何面积完全一致），内部重心坐标插值产生 44,094 种平滑色彩过渡，光栅化与片段着色完全正确。
- **Wine WASAPI 至原生 OHAudio 桥接真机验证（M3 阶段 3）**：
  - **组件架构**：Wine WASAPI COM 接口（`mmdevapi.dll`）协商 48000Hz 立体声 32bit Float PCM -> 调入 `winealsa.drv` / `winealsa.so` -> 经由自研 ALSA shim（`libasound_shim.c` / `libasound.so.2`）将 Float32 自动转码为 S16LE -> 通过 UNIX Domain Socket 流式发送至原生 musl 独立音频服务 `hd_audio_server` -> 调用 OpenHarmony 原生 `/system/lib64/ndk/libohaudio.so`（`OH_AudioStreamBuilder` / `OH_AudioRenderer`）写入底层音频硬件。
  - **FEX 栈保护与互斥锁热修**：编写自动化热修脚本 `artifacts/wine-ohos/patch_audio_binaries.py`，修补 `mmdevapi.dll`（清除 `%fs` 栈金丝雀指令）与 `winealsa.so`（清除 PLT pthread_mutex 栈金丝雀），规避 FEX 64 位模拟下的 `%fs:0x10` 段寄存器未映射段错误。
  - **端到端音频验证**：`pe_wasapi_hello.exe` 成功启动音频流，生成 440Hz 正弦波，`hd_audio_server` 实时接收并写入硬件 19,200 字节，干净退出返回 42。
- **综合交互式 3D 图形、音频与输入应用真机验证（M3 阶段 4）**：
  - **一体化应用架构**：编写 `pe_d3d11_audio_cube.cpp`，集成了基于 SM 4.0 HLSL 的 3D 六面彩色立方体着色器、Direct3D 11 动态常量缓冲（Constant Buffer）三维旋转变换、WASAPI 实时和弦合成（C-G-Am-F 和弦循环与音高调制）、交互式键盘与鼠标事件响应。
  - **全链路自动化验证**：测试脚本 `artifacts/wine-ohos/test-m3-stage4.sh` 同时拉起 `virgl_test_server` (Venus)、`hd_audio_server` (OHAudio) 与 `hd_compositor` (Wayland)。在自动化模式下连续模拟 `KEY_RIGHT`（右旋加速）、`KEY_UP`（上旋加速）、`KEY_SPACE`（音频和弦推进与银铃音效）及鼠标点击。
  - **像素与音频双重达标**：`hd_compositor` 捕获全部 22 帧并在 `d3d11_cube_frame.png` 中完美保存 3D 立方体多色投影（全屏 281,872 像素中高饱和彩色像素 39,964 个占比 14.2%，红绿蓝三色桶均强占位），音频服务器成功写入 19,200 字节，应用干净返回 42 退出。
- **OpenHarmony 原生 OHAudio 音频通路验证**：
  - 独立 C 探针 `probes/ohaudio_beep.c` 经鸿蒙 NDK 编译并签名，在 HAD-W32 HiShell 域直接调用 `/system/lib64/ndk/libohaudio.so`。
  - 成功创建 `AUDIOSTREAM_TYPE_RENDERER`（48000Hz 立体声 16bit PCM，GAME 场景），平稳播放 2 秒 440Hz 正弦波测试音；系统 `hilog` 确认音频流成功接入 `audio_server/HpaeSinkOutputNode` 主扬声器 sink，返回 42。

### 原生 ARM64 Steam 与 Proton 兼容层真机验证（`tools/steam-ohos/`、`artifacts/steam-ohos/`）
- **原生 ARM64 Steam 大屏渲染（M4 阶段 1）**：
  - 使用 `tools/steam-ohos/download_arm64_steam.py` 拉取 Valve `steam_client_steamdeck_publicbeta_linuxarm64`（`steamrtarm64/steam` + `steamwebhelper`），配合 `patch_ld_so.py`、`patch_libc_so.py` 与 `ohos_preload.c`（含 System V IPC、`/proc/comm`、本地回环 `lsof` 端口查询拦截以通过 `WebUITransport` WebSocket 校验、glibc→musl 子进程 `LD_PRELOAD`/`LD_LIBRARY_PATH` 隔离）。
  - 在 MateBook Pro 上经 `hd_compositor` + `Xwayland` 成功渲染 1280×720 Steam Big Picture（`-gamepadui`）登录页，在线获取 Steam 手机扫码二维码，接入鸿蒙系统字体 `HarmonyOS_Sans_SC.ttf` 与 `Asia/Shanghai` 时区，存档校验截图 `artifacts/steam-ohos/steam_gamepadui_signin.png`。
- **HarmonyDeck Proton 兼容层（M4 阶段 2）**：
  - 新增 `tools/steam-ohos/harmonydeck-proton/`（`compatibilitytool.vdf`、`toolmanifest.vdf`、`proton`）与 `configure_steam_compat.py`；Steam 真机日志 `compat_log.txt` 确认：`Mapping AppID 0 to tool "harmonydeck_proton" with priority 75`、`Registering tool harmonydeck_proton`、`Loaded manifest for tool harmonydeck_proton`。
  - 端到端验证从 ARM64 glibc + `libohos_steam_preload.so` 污染环境执行 `harmonydeck-proton/proton waitforexitandrun pe_d3d11_audio_cube.exe`，成功跨越 glibc→musl 边界拉起 `FEX` + x86_64 Wine 9.0 + DXVK + Venus (Maleoon 916) + `hd_audio_server`，渲染 21 帧 3D 彩色立方体（`artifacts/steam-ohos/proton_fex_d3d11_cube.png`），写入 OHAudio 音频流，干净退出返回 42。
- **HAP 真机屏幕上显与交互输入闭环（M4 阶段 3）**：
  - 升级 `artifacts/wine-ohos/hd_compositor.c`（原子写帧、自动重连 TCP `8345` 推帧、`wl_seat` 指针+键盘与 `XKB_V1` 键映射、TCP `8346` 输入接收）及 HarmonyDeck HAP（`app/entry/src/main/ets/pages/Index.ets` 与 NAPI 输入桥接）。
  - 真机实测：Steam 大屏 1280×720 画面实时推流至 MateBook Pro 屏幕上的 HarmonyDeck HAP `<XComponent>`（连续 ACK 290+ 帧），并通过 `127.0.0.1:8346` 注入鼠标点击与键盘键入（`harmonydeck` + `Tab` + 密码），Steam 登录框实时响应并渲染输入内容（`artifacts/steam-ohos/steam_gamepadui_interactive.png`）。

---

## 三、架构

```
鸿蒙 HAP（ArkTS，签名 ACL 含 ALLOW_WRITABLE_CODE_MEMORY）
 ├─ 启动器 UI / Steam 大屏（迁移自 DroidDeck 的交互与商店逻辑）
 ├─ 进程内嵌 Wayland 合成器 + EGL→XComponent 上屏（参考 WineHua）
 ├─ OHAudio host broker（参考 WineHua）
 └─ NCP broker  ──OH_Ability_StartNativeChildProcess──▶ 原生子进程
        ├─ Steam 客户端（原生 ARM64 Linux glibc，steamrtarm64/steam + steamwebhelper）
        │    ├─ 大屏 UI / 商店 / 下载解包（原生 aarch64 执行，无模拟损耗）
        │    └─ [启动游戏] ──▶ compatibilitytools.d/droiddeck-proton-arm64
        └─ FEX（arm64，musl，静态 libc++）
             └─ x86_64 Proton/Wine + 游戏（FEX 翻译执行）
                  └─ DXVK/VKD3D → Venus/virgl → Maleoon Vulkan（BCn 转码）
```

Steam 客户端本体直接采用 Valve 官方原生 ARM64 构建，通过轻量 ARM64 glibc sysroot 运行在麒麟 X90 上，UI 与下载全原生无性能折损；Windows 游戏启动时通过 Proton 兼容层调用 FEX 翻译执行 x86_64 Wine + 游戏。显示路径使用内嵌 Wayland 合成器，音频使用 OHAudio。保留 x86-64 Steam 仅作为 VAC 反作弊游戏的备选兜底。

---

## 四、组件映射：DroidDeck → HarmonyDeck

| DroidDeck 组件 | 鸿蒙方案 | 状态 |
| --- | --- | --- |
| Android 启动器/UI（Kotlin ~1422 文件） | 重写为 ArkTS HAP（MVP 只迁 Steam/会话/运行时/输入子集） | 待做 |
| proot Linux 容器 | 去掉（ARM64 glibc sysroot 独立放置；FEX 自带 RootFS 重定向） | 设计确定 |
| FEX（x86→arm64） | **FEX 交叉编到鸿蒙 musl** | HiShell 域已通过静态/动态 x86-64 执行测试 |
| Valve ARM64 Proton + glibc Steam | **原生 ARM64 Steam (glibc sysroot) + FEX Proton (x86_64 游戏兼容)** | 已跑通原生大屏渲染、交互输入与 `harmonydeck_proton` 注册及 FEX 游戏拉起（待用户登录实测 Steam 库游戏） |
| 进程模型（fork/proot 子进程） | NCP `OH_Ability_StartNativeChildProcess` + broker 中继 | 待做（参考 WineHua） |
| gamescope 合成器 | 进程内嵌 Wayland 合成器 + winewayland | 基础实现已跑通（hd_compositor） |
| 音频（PulseAudio sink） | OHAudio host broker / hd_audio_server | 基础实现已跑通（M3 阶段 3/4 验证通过） |
| 图形（Turnip/Vulkan、DXVK/VKD3D） | 系统 Maleoon Vulkan；DXVK/VKD3D 经 Wine/Proton；BCn 转码 | 基础实现已跑通（M3 阶段 1/2/4 验证通过） |
| 输入/手柄 | 鸿蒙输入事件 → winewayland 注入；手柄 | 基础实现已跑通（M3 阶段 4 验证通过） |
| 其他商店（GOG/Epic/Xbox/EA…） | MVP 不做（任务书只要 Steam） | 搁置 |

---

## 五、里程碑（到验收标准）

- [x] **M-1 FEX 构建与真机启动**　`FEX` 和 `FEXServer` 构建成功，FEX 在 HiShell 域跑到连接 FEXServer。
- [ ] **M0 HAP 内 JIT 验证**　确认能否取得 ACL 含 `ALLOW_WRITABLE_CODE_MEMORY` 的调试 profile，并用 HarmonyDeck 探针验证匿名可执行内存。
- [x] **M1 FEX 翻译执行**　HAD-W32 的 HiShell 域中，`FEX ./fexhello` 连续三次打印 `FEX-OK: x86_64 translated on HarmonyOS` 并返回 42。
- [x] **M2 Wine/Proton 跑通**：
  - [x] **控制台与动态链接**：动态 ELF（`elfhello`）通过；x86_64 Wine 9.0 经 FEX 运行控制台程序 `pehello.exe`，输出 `FEX-WINE-OK: Windows x86_64 on HarmonyOS` 并返回 42。
  - [x] **GUI 与 Wayland 渲染**：原生 musl 独立 Wayland 合成器 `hd_compositor`（支持 xdg_shell、viewporter、pointer_constraints、relative_pointer）在 HAD-W32 运行；Wine 9.0 加载 `winewayland.drv` 连接合成器，渲染 Win32 窗口程序 `pe_gui_hello.exe`，首两帧 400x300 SHM 缓冲完美上屏并导出为 `frame-1.png`，窗口消息泵响应 `WM_PAINT`/`WM_DESTROY` 干净退出返回 42。
- [x] **M3 游戏图形与音频运行**：
  - [x] **阶段 1：D3D11 基础管线与 SwapChain 渲染**：DXVK + Venus + Maleoon 916 + Wayland Presentation 跑通，`pe_d3d11_hello.exe` 成功渲染 20 帧清屏画面至 `hd_compositor`，像素抓图验证无误。
  - [x] **阶段 2：3D 图元与着色器管线（Triangle）**：着色器动态编译（HLSL -> DXBC -> SPIR-V）、管线状态（PSO）构建与 3D RGB 三角形重心颜色插值光栅化绘制真机验证完毕（`d3d11_triangle_rgb.png`，44,094 种插值色彩，面积精度吻合）。
  - [x] **阶段 3：音频管线（OHAudio sink）**：Wine WASAPI COM 经 ALSA shim (`libasound.so.2`) 和 UNIX socket 连通 OpenHarmony 原生 `hd_audio_server`，写入底层硬件扬声器，返回码 42。
  - [x] **阶段 4：真实 3D 游戏/应用验证**：`pe_d3d11_audio_cube.exe` 综合运行 D3D11 3D 六面彩色立方体着色与旋转、WASAPI 实时和弦音频合成及键盘鼠标交互事件响应，经 `hd_compositor` 捕获呈现画面（`d3d11_cube_frame.png`），进程干净返回 42。
- [ ] **M4 Steam**：
  - [x] **阶段 1：原生 ARM64 Steam 启动与大屏渲染**：`steamrtarm64/steam` + `steamwebhelper` 在 MateBook Pro 原生运行，`WebUITransport` 与在线扫码二维码正常，渲染 1280×720 `-gamepadui`。
  - [x] **阶段 2：Proton 兼容层接入 FEX**：`harmonydeck_proton` 注册为 Steam 默认兼容工具（`compat_log.txt` 验证通过），实测从 glibc+preload 环境经 `proton waitforexitandrun` 跨边界拉起 musl FEX + Wine 9.0 + DXVK + OHAudio 返回 42。
  - [x] **阶段 3：HAP 屏幕直显与键鼠触控交互**：HarmonyDeck HAP `<XComponent>` 通过 TCP `8345`/`8346` 实时显示 Steam 大屏并回传键鼠/触控事件（实测点击输入框并键入账号密码）。
  - [ ] **阶段 4：登录、浏览库与库内游戏启动**：用户扫码/账密登录后验证库同步、下载安装及从 Steam UI 点击启动真实 Windows 游戏。
- [ ] **M5 交付**：源码、安装包、已验证功能与已知问题说明。

---

## 六、技术选型

- **A 翻译器**　FEX 是 DroidDeck 使用的方案，本轮保留为验证主线。WineHua 的 box64 集成供参考。
- **B Steam 形态**　采用 DroidDeck 原版原生 ARM64 Steam（`steamrtarm64/steam` + `steamwebhelper`），配合轻量 ARM64 glibc sysroot 运行客户端本体（保证 UI 交互、CEF 渲染及下载解压的原生性能）；游戏启动时通过 Steam Compatibility Tool 调用 FEX 翻译执行 x86_64 Proton/Wine。保留 x86-64 Steam 仅作为 VAC 反作弊游戏的备选兜底。

---

## 七、风险与未知

- FEX 运行时尚需验证动态 x86-64 ELF 与 RootFS、32 位客户机，以及 Wine/Proton 的多线程和信号行为。
- 显示：无 DRM/gamescope，须自研/移植内嵌 Wayland 合成器（WineHua 证明可行，但是实打实的工作量）。
- 性能：FEX 翻译 + 软件合成 + BCn 转码的综合开销，游戏实际帧率未知。
- 上层：ArkTS 重写 DroidDeck 启动器 + Steam 集成是最大的新增工作量。

---

## 八、约束

- 开发机与真机都**不修改系统设置、不用 sudo**；真实家目录/设备改动先征求同意。
- 复用：`~/apps/HW` 的 SDK/签名材料、`distrobox ubuntu-harmony` 构建环境、nix-ohos 的 OHOS musl 交叉编译经验、WineHua（GPL-3.0）的机制参考。

---

## 九、仓库物料

| 路径 | 内容 |
| --- | --- |
| `app/` | 探针 HAP（ArkTS + NAPI 原生探针）；`tools/deploy.sh` 一键部署 |
| `probes/` | 独立 OHOS C 探针（caps/lowmem/vkinfo）+ `build.sh`（交叉编译+自签名） |
| `tools/sign-hap.sh`、`tools/deploy.sh`、`tools/build-fex-ohos.sh` | 签名、部署、FEX 构建脚本 |
| `patches/fex/fex-ohos.patch`、`patches/fex/fex-ohos-runtime.patch`、`patches/fex/ohos_compat.h` | FEX 鸿蒙构建与运行时补丁（含 39 位 VA 截断与 RootFS 遍历） |
| `artifacts/fex-ohos/` | 编好的 `FEX`/`FEXServer`（aarch64 OHOS）、`fexhello`/`elfhello` 测试程序、spike README |
| `artifacts/wine-ohos/` | `hd_compositor.c`（鸿蒙原生 Wayland 合成器）、`pe_gui_hello.c`（Win32 GUI 测试程序）、`test-m2-gui.sh`、`frame-1.png`（渲染帧抓图）、`pehello.exe`、`wine-tmpdir-probe.so`、完整复现文档 |
| `third_party/DroidDeck`、`third_party/WineHua` | 迁移对象 + 参考实现 |
