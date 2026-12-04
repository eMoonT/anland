# MediaTek 天玑（Arm Mali）适配说明

本文说明 anland 如何在不使用厂商闭源图形栈的前提下驱动天玑 SoC 的 Mali GPU，
以及它与骁龙（Adreno/kgsl）路径的差别。

## 1. 为什么需要单独一层

| | 骁龙 / Adreno | 天玑 / Mali（kbase） |
|---|---|---|
| 内核接口 | `/dev/kgsl-3d0` + `msm` DRM render node | 仅厂商 `mali_kbase` CSF：`/dev/mali0` |
| DRM render node | 有（`/dev/dri/renderD128`） | **没有**（显示控制器只有 card 节点） |
| OpenGL | Mesa freedreno 直连 | 只能 Zink（Vulkan 之上的 GL） |
| Vulkan | 无 | PanVK kbase（[Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) 分支） |
| dmabuf 分配 | msm/GBM | `/dev/dma_heap/system` |
| modifier | 线性（含 1274 怪值） | ARM AFBC 16×16 / U-interleaved / LINEAR |

因此 anland 原有的 `ANLAND_DRM_DEVICE=/dev/dri/renderD128` 硬编码、以及各启动器
里写死的 `MESA_LOADER_DRIVER_OVERRIDE=kgsl`，在天玑上都会指向不存在的设备。

## 2. 组件栈

```
应用 (GL/GLES)          Xwayland / 桌面客户端
      │                        │
   Zink (Gallium)         glamor → llvmpipe（无 GBM 节点时的回退）
      │
 PanVK kbase  ── /dev/mali0 (mali_kbase CSF) ── Mali-G925/Immortalis
      │
 anland 合成器（KWin 6.8 / niri / denial）：EGL surfaceless + dmabuf 导入
```

关键点：合成器**不**通过 DRM render node 渲染，而是创建 surfaceless EGL display
（`EGL_PLATFORM_SURFACELESS_MESA`），由 PanVK 分配 dmabuf，再交给 anland daemon。

## 3. 构建并安装 Mesa

`producers/mesa-kbase/build.sh` 使用标准 Meson，不再调用上游 fork 的
`build.sh --deb`，因此 Arch 上不需要 dpkg：

```sh
cd producers/mesa-kbase
./build.sh --check                 # 检查 meson/ninja/mako/yaml
./build.sh --dry-run               # 只打印 Meson 命令，不克隆不编译
./build.sh --build                 # 配置 + 编译
sudo ./build.sh --install          # meson install 到 /usr
sudo ./build.sh --package arch     # 产出 .pkg.tar.zst（pacman -U）
sudo ./build.sh --package deb      # 产出 .deb（Debian/Ubuntu）
```

构建同时启用 PanVK、Gallium（panfrost + zink）与 EGL/GLES2——anland 的 GL 走
Zink，只构建 Vulkan ICD 不够。

源码选择：

```sh
./build.sh --repo alhkxsj          # 默认：带 dma-buf / WSI，anland 零拷贝需要
./build.sh --repo funnymdzz        # 纯 Meson 的 kbase 分支，WSI 尚未实现
./build.sh --repo https://.../mesa --ref some-branch
```

`funnymdzz/mesa` 的 kbase 后端把 dma-buf 导入与 WSI 列为 future work，能点亮
Vulkan 但合成器拿不到可导入的缓冲，适合验证驱动而不是日常桌面。

Panfrost 与 PanVK 会置位 `with_driver_using_cl`，从而强制构建 CLC，而 CLC
需要 LLVM。脚本默认 `--llvm=auto`：

- 找到 `LLVMSPIRVLib` → `-Dllvm=enabled`
- 没找到但有系统的 `mesa_clc` + `vtn_bindgen2` → `-Dllvm=disabled -Dmesa-clc=system`
- 两者都没有 → 构建前停下并给出安装命令

Arch 上装 LLVMSPIRVLib（它不在 `llvm` 包里）：

```sh
sudo pacman -S llvm clang spirv-llvm-translator
```

Debian/Ubuntu：

```sh
sudo apt install llvm clang libllvmspirvlib-dev
```

也可以显式指定 `--with-llvm` 或 `--no-llvm`。

安装与打包都会把产物重命名，避免覆盖发行版自带的 panfrost 驱动：

```
/usr/lib/<libdir>/libvulkan_panfrost_kbase.so
/usr/share/vulkan/icd.d/panfrost_kbase_icd.<arch>.json
```

Arch 上安装本地包：

```sh
sudo pacman -U --overwrite '/usr/lib/*' mesa-panvk-kbase-*.pkg.tar.zst
```

`--overwrite` 是必要的：EGL/Gallium 的库名与发行版 `mesa` 相同，pacman 会报
文件冲突；Vulkan 驱动与 ICD 已重命名，不会冲突。

## 4. 启动器行为

所有 producer 启动脚本（KDE / GNOME / niri / mango / Hyprland / denial / gamescope）
统一调用 `producers/common/startup/gpu-profile.sh`：

```sh
. /usr/lib/anland/gpu-profile.sh   # 或与启动脚本同目录
anland_gpu_apply                   # 探测并导出环境
anland_gpu_report                  # 诊断输出
```

检测顺序：

1. `ANLAND_GPU_PROFILE` 显式指定（非法值会被忽略）
2. `/dev/kgsl-3d0` → `adreno-kgsl`
3. `/dev/mali0` → `mali-kbase`
4. render node 的 DRM driver 为 `panthor`/`panfrost` → `mali-panthor`
5. 设备树 compatible 含 `mediatek,mt*` → `mali-kbase`；含 `qcom,*` → `adreno-kgsl`
6. 否则 `software`

`mali-kbase` 导出的环境：

```
MESA_LOADER_DRIVER_OVERRIDE=zink
GALLIUM_DRIVER=zink
PANVK_KBASE_DEVICE=/dev/mali0
PAN_KMOD_RESTRICT_TO_BACKENDS=kbase
PANVK_KBASE_WSI_NATIVE=1
PANVK_KBASE_DRI3=raw
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/panfrost_kbase_icd.aarch64.json
ANLAND_ALLOW_NO_DRM=1
ANLAND_GPU_HAS_DRM_NODE=0
```

同时清除继承来的 `ANLAND_DRM_DEVICE` / `KWIN_RENDER_NODES` / `XWAYLAND_GBM_DEVICE`，
避免指向不存在的节点。`ANLAND_GPU_KEEP_ENV=1` 可保留调用方已有的 Mesa 环境。

## 5. 合成器支持矩阵（天玑）

| 合成器 | 状态 | 说明 |
|---|---|---|
| KWin 6.8+ | 支持 | 走 surfaceless EGL；`createOpenGLBackend(RenderDevice*)` 可为空 |
| KWin 6.6/6.7 | 不支持 | 上游在 OpenGL 初始化时解引用 `drmDevice()`，无节点会崩；后端会明确报错 |
| niri | 支持 | `egl_device_for_env()` 枚举不到设备时自动 surfaceless；dmabuf feedback 回退 v3 |
| denial | 支持 | 不传 `--render-device` 时后端自建 surfaceless EGL |
| gamescope | 实验 | Zink + PanVK 可用；Steam 的 ANGLE 时间戳 workaround 保留 |
| mango (wlroots) | 降级 | 无 DRM 节点时用 pixman 渲染（`WLR_RENDERER_ALLOW_SOFTWARE=1`） |
| Hyprland (aquamarine) | 不支持 | `start()` 强依赖 render node，启动器直接给出提示 |

## 6. 已知限制

- **Xwayland 走软件 glamor**：没有 GBM 设备，X11 应用（含 Wine/Steam 的 X11 路径）
  由 llvmpipe 渲染。Wayland 原生客户端不受影响。
- **KWin 6.7 及更早不可用**：见上表。
- **AFBC**：PanVK 导出的 dmabuf 可能带 ARM AFBC modifier；anland 的导入路径按
  modifier 原样传递，若客户端（如某些 Xwayland 版本）不接受，会回退到线性。
- **性能**：GL 经 Zink 有一层转换开销；参考 mesa 分支在 G925 上的实测见其
  `docs/panvk-kbase/STATUS.md`。
- **内核**：需要厂商 `mali_kbase` CSF 驱动（UAPI 1.30）与 `/dev/mali0` 权限；
  chroot/容器需把该节点和 `/dev/dma_heap/system` 一起挂进去。

## 7. 验证

```sh
# 驱动与 ICD
vulkaninfo --summary | grep -E 'driverName|deviceName'
# GL 栈（应为 zink / PanVK）
glxinfo -B | grep -E 'OpenGL renderer|OpenGL version'
# 探测结果
ANLAND_GPU_QUIET=0 anland_gpu_report
# 设备节点
ls -l /dev/mali0 /dev/dma_heap/system
```

`gpu-profile.sh` 与启动器的回归测试：

```sh
producers/common/tests/gpu-profile-test.sh
producers/common/tests/launcher-integration-test.sh
```
