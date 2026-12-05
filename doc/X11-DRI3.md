# X11（DRI3）GPU 呈现现状与处理方案

本文记录天玑 / Mali（kbase，无 DRM render node）环境下 X11 应用 GPU 呈现
问题的完整分析，以及本分支采取的处理方式。

## 1. 结论先行

**X11 应用在这套栈上拿不到 GPU 呈现，是 X server 侧的结构性限制，不是一个
环境变量或单一补丁能修好的。** 本分支不承诺"修好 DRI3"，而是：

1. 在 satellite 转发 dmabuf 的边界做一次**防御性 modifier 归一化**，把私有的
   `0x4fa` 映射回 LINEAR（对齐 anland 现有 `xwayland.patch` 的同类处理）；
2. 提供**诊断脚本**，让使用者能确认卡在哪一环；
3. 提供**可选的 Wayland 后端环境变量**，让 X11 工具包直接走 Wayland 原生后端
   ——这是目前唯一已在真机验证可用的 GPU 路径；
4. 如实记录哪些方案不可行，避免后续重复踩坑。

## 2. 为什么 X11 GPU 走不通

链路涉及三层，任何一层缺能力都会退化到软件渲染：

```
X11 应用 ──DRI3/Present──► X server ──dmabuf──► satellite ──► niri/合成器
   │                          │
   │                     Xwayland 需要 GBM device
   │                     (DRM render node)
   │
   └─ Mesa x11 WSI: PANVK_KBASE_DRI3=raw 需要 X server 支持 raw-FD
```

### 2.1 Xwayland：DRI3 依赖 GBM + render node

Xwayland 的 glamor 只有一条 EGL 后端（`xwayland-glamor-gbm.c`）：

```c
xwl_glamor_gbm_init_main_dev(): 需要 compositor 广告的 main_dev render node
gbm_create_device(xwl_gbm->drm_fd): 必须拿到 DRM render fd
glamor_egl_get_display(EGL_PLATFORM_GBM_MESA, gbm)
```

天玑 kbase 只有 `/dev/mali0`，没有 `/dev/dri/renderD128`；`gpu-profile.sh`
也会主动 unset `XWAYLAND_GBM_DEVICE`。因此 `gbm_create_device()` 无法成功，
glamor 回退 llvmpipe，DRI3 不初始化。源码里 55 处 `gbm_bo_*` 依赖，改成
EGLImage 直传是重写级改动。

### 2.2 satellite：只转发 dmabuf，不实现 DRI3

`xwayland-satellite`（Supreeeme 上游 v0.8.x）的角色是 Wayland client +
Wayland server + X11 WM。它 spawn Xwayland 并把 linux-dmabuf / wl_drm /
syncobj 全局**透明转发**给 host compositor：

- `src/server/dispatch.rs`：`zwp_linux_buffer_params_v1` 的 add/create_immed
- `src/server/event.rs`：dmabuf feedback 的 MainDevice / FormatTable / Tranche

它自身不实现任何 X11 扩展（DRI3 / Present 都由 Xwayland 提供），因此无法在
satellite 层"补一个 DRI3"。

### 2.3 Mesa：raw 模式只适配 Termux:X11

`PANVK_KBASE_DRI3=raw` 走 `x11_use_raw_fd_modifier`：DRI3 PixmapFromBuffers
里直接传裸 dma-buf fd + 私有 modifier `1274`（`0x4fa`），且不依赖 DRI3 fence。
这是为 Termux:X11 / Winlator 这类自研 X server 设计的。

- xwayland-satellite：无 DRI3 → raw 模式没有消费者
- 真 Xwayland：DRI3 走 loader_dri3 → GBM → render node，也不消费 raw fd
- Mesa 的 `x11_surface_get_support()` 要求 `has_dri3` 为真；Xwayland 不广告
  DRI3 时直接判不支持

所以 `PANVK_KBASE_DRI3=raw` 在 anland 栈里没有生效路径。

## 3. 已评估并否决的方案

| 方案 | 结论 | 原因 |
|---|---|---|
| 改 `xwayland.patch` 让 Xwayland 用 kbase GBM | 不可行 | Mesa 没有 kbase GBM 后端；`gbm_create_device()` 依赖 DRM fd |
| 在 satellite 实现 DRI3 扩展 | 不可行 | satellite 无 X11 扩展框架；扩展属于 Xwayland |
| 用 vkms 提供虚拟 render node | 不解决 | glamor 需 GBM/EGL，PanVK kbase 无 GBM；Zink/kopper 回到 XCB WSI 仍需 DRI3 |
| 换 Termux:X11 式 X server | 非 drop-in | 走 Android Surface 自有显示链路，与 anland 的 Wayland socket 不共用 |
| 移植 aniri fork 的 modifier 归一化 | 对 Mali no-op | 它是 KGSL UBWC `0x4fa→QCOM_COMPRESSED`，Mali 不发该值 |

## 4. 本分支采取的措施

### 4.1 satellite 防御性 modifier 归一化

`producers/niri/satellite/satellite.patch` 在 `zwp_linux_buffer_params_v1::Add`
转发路径把私有 modifier `0x4fa`（=1274）映射回 `DRM_FORMAT_MOD_LINEAR`（0）。

- 与 anland 现有 `xwayland.patch` 的 `modifier == 1274 → LINEAR` 处理一致；
- 只匹配精确值 `0x4fa`，保留 LINEAR / ARM AFBC / QCOM 等所有真实 modifier；
- 通过 `sources.json` 的 sha256 校验，接入 Debian13 / Ubuntu2604 / Fedora43/44/45
  的 niri 构建链（`anland_prepare_latest_git_source` 的 patch 参数）。

这是**防御性**改动：在标准 kbase 栈上它不会触发（Mali 不发 `0x4fa`），但如果
接入任何走 raw-FD DRI3 的 X server，它能避免非法 modifier 导致 wl_buffer 被拒。

### 4.2 Wayland 原生后端（唯一 GPU 路径）

`producers/common/startup/x11-wayland-env.sh`（可选 source）导出工具包的
Wayland 后端变量：

```sh
SDL_VIDEODRIVER=wayland   GDK_BACKEND=wayland,11
QT_QPA_PLATFORM=wayland   EGL_PLATFORM=wayland
_JAVA_AWT_WM_NONREPARENTING=1
```

真机已验证：Godot 4.3 的 Wayland 后端 + Vulkan Mobile 在 Mali-G925 上正常；
glmark2-es2-wayland 2494 分。带这些后端的程序应直接用 Wayland 运行，不走 X11。

启用方式：

```sh
. producers/common/startup/x11-wayland-env.sh   # mali-kbase 下自动生效
# 或显式：
ANLAND_X11_WAYLAND_PREFER=1 . producers/common/startup/x11-wayland-env.sh
```

### 4.3 诊断脚本

```sh
producers/common/tests/x11-gpu-diagnose.sh
```

检查 X server 进程、DRI3/Present 扩展、GLX renderer、设备节点、render node，
并按 GPU profile 给出结论。


## 5.1 常见报错：vkmark "DRI3 not available" / glXChooseFBConfig failed

```
DRI3 not available
Error: glXChooseFBConfig() failed
Error: Couldn't get GL visual config!
```

这不是 vkmark 的 bug，而是它选了 **xcb winsys**：vkmark 在 `DISPLAY` 存在时会
优先探测 X11（`src/ws/xcb_window_system_plugin.cpp`），X11 路径要求 X server 提供
DRI3 extension；kbase 上 Xwayland 没有 DRI3，于是失败。

vkmark 自带 **Wayland winsys**（`src/ws/wayland_window_system_plugin.cpp`），
直接走 PanVK 的 `VK_KHR_wayland_surface`，不经过 DRI3。用法：

```sh
# 在合成器会话里（WAYLAND_DISPLAY 已导出）
vkmark --winsys wayland --present-mode mailbox

# 或用仓库提供的包装脚本，它会清掉 DISPLAY 并校验 Wayland socket：
producers/common/startup/vkmark-wayland.sh --present-mode mailbox
```

包装脚本确认 `$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY` 存在后才运行，避免选到不存在的
socket。真机上 `vkmark --winsys wayland` 与
`glmark2-es2-wayland` 走的是同一条 PanVK/Zink GPU 路径。

同理，任何报 "DRI3 not available" 的 Vulkan/GL 工具，先看它有没有 Wayland 或
headless 后端：

```sh
vkmark --winsys headless          # 无窗口，纯 Vulkan 计算/渲染管线
glmark2-es2-wayland               # GL ES via Zink + PanVK
vulkaninfo --summary              # 只查设备，不需要 WSI
```

纯 GLX 工具（glxinfo、部分只支持 X11 的基准）没有 Wayland 后端，只能软件渲染，
无法在这套栈上得到 GPU 数据。

## 5. 建议

- 需要 GPU 的应用：优先选 Wayland 后端（Godot、SDL2、GTK、Qt、Flatpak Blender）。
- 必须用 X11 的应用：接受软件渲染，或改用带 Wayland 后端的构建。
- 想彻底解决：需要给 Xwayland 增加不依赖 GBM/render-node 的 DRI3 后端，
  或为 kbase 实现 GBM/DRM shim——这属于上游 X server / Mesa 的工程，超出
  anland 补丁范围。

## 6. 相关上游

- Supreeeme/xwayland-satellite — 上游 satellite
- Ac1d1x/xwayland-satellite-for-aniri — KGSL modifier 归一化的参考实现
  （其 `0x4fa→QCOM_COMPRESSED` 为高通专有，本文未直接采用映射值，只借鉴机制）
- Alhkxsj/mesa `docs/panvk-kbase/ARCHITECTURE.md` — raw DRI3 模式说明
