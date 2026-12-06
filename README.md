# Anland（天玑适配分支 `dimensity-mali`）

Anland 是一套显示协议栈：daemon 作为撮合者（至多一个 consumer + 一个 producer，
通过 SCM_RIGHTS 传 fd），Android 端 consumer 持有 dmabuf 并呈现画面，Linux 端
producer（合成器）往共享缓冲里渲染。本分支在上游 V3 协议之上做三件事：

1. **天玑（MediaTek Dimensity）GPU 适配**——让 Mali 机器在 Droidspaces + Anland 里用上硬件渲染；
2. **mesa-kbase 的可复现编译安装**——PanVK kbase 后端的 Mesa fork 固定版本构建；
3. **整体代码重构**——五阶段渐进重构，全程冻结 V3 线协议 ABI 与骁龙行为。

目标设备：天玑 9400+（GPU 为 Immortalis-G925 MC12，PAN_ARCH 13、CSF 架构，
内核 DDK r49p1 / kbase CSF UAPI 1.30）。

---

## 1. 天玑兼容性适配情况

### 核心问题与渲染栈

天玑的 Mali GPU 只通过厂商 `mali_kbase`（CSF）暴露为 `/dev/mali0`，**没有 DRM
render node**。原启动器写死 `/dev/dri/renderD128` + `kgsl`，在天玑上必然失败。
本分支的正确栈是：

```
OpenGL ──► Zink ──► PanVK (kbase 后端) ──► /dev/mali0
Vulkan ──► PanVK 原生 WSI (Wayland) ──────► /dev/mali0
```

`producers/common/startup/gpu-profile.sh` 在运行时探测 GPU 档案
（`adreno-kgsl` / `mali-kbase` / `mali-panthor` / `software`）并导出对应环境
（含 `PANVK_KBASE_DEVICE`、`PANVK_KBASE_WSI_NATIVE=1`、`PANVK_KBASE_DRI3=raw`、
`VK_ICD_FILENAMES` 指向 kbase ICD），启动器不再手写 Mesa 环境。骁龙行为不变。

### 真机验证结果（2026-12-05，天玑 9400+）

| 项目 | 结果 |
|---|---|
| 软件档位（llvmpipe）出画 | ✅ |
| GPU 档位（PanVK）出画 | ✅ |
| pacing（31800 帧 @120Hz） | submit_to_flip mean 0.11–0.29 ms，worst_window 多数 ≤6 ms；dropped 4 帧 |
| glmark2-es2-wayland | **2494 分**（800×600），34 个场景全过、零渲染错误；GL_RENDERER 为 `zink Vulkan 1.4 (Mali-G925-Immortalis MC12 (MESA_PANVK))` |
| Godot 4.3（官方 arm64） | 编辑器与游戏运行时均以 **Vulkan Mobile** 渲染器在原生 Wayland 下运行（Device: Mali-G925-Immortalis MC12）；项目管理器走 Zink 的桌面 GL 4.6 Core 正常 |
| vulkaninfo | 清洁 ICD 目录后可正常枚举 PanVK（`panvk is not a conformant` 警告属正常） |

### 已知限制

- **X11 应用的 GPU 呈现需要换装 Xwayland**：xwayland-satellite 不提供 DRI3，
  发行版 Xwayland 因无 DRM 设备同样不提供 DRI3；fork 的 `DRI3=raw` 只对
  Termux:X11 式（直接发 dmabuf fd）的 X 服务器有效。解法是
  `producers/xwayland-kbase/`：带 DRI3 dma-buf 直通后端的 Xwayland
  （独立仓库 eMoonT/xwayland-kbase），构建安装后把其启动器目录放到 PATH
  前端即可，Anland 本体零改动；已实测 glmark2-es2/vkcube/Godot（X11）
  出画。原始分析见 [doc/X11-DRI3.md](doc/X11-DRI3.md)，
  本分支另给 satellite 加了防御性 modifier 归一化（`0x4fa`→LINEAR），并提供
  `producers/common/tests/x11-gpu-diagnose.sh` 诊断脚本。仍未解决的是
  Chromium 走 X11 时 GPU 进程丢失 PanVK 设备（mesa-kbase 的 X11 WSI 层
  问题），Chromium 请用 `producers/common/startup/chrome-wayland.sh`。
- **Debian 版 Blender 仍无法完整启动**：其构建只有 X11 后端（GHOST 只列 X11）。
  换装 xwayland-kbase 后它能启动并渲染界面对话框，但被 PanVK 的顶点级
  SSBO 上限挡住（GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS=0，Mali 分块架构的
  vertexPipelineStoresAndAtomics 限制，属驱动层，与显示链无关）。
- **mesa-kbase 安装会覆盖发行版 Mesa**：fork 的 gallium 只有 panfrost + zink、
  没有 llvmpipe，装后纯软件 GL 档位不可用；重装发行版 Mesa 包可恢复，但会把
  发行版 Vulkan ICD 一并装回（见第 2 节的 ICD 注意事项）。
- **音频**需要容器里装 `pipewire` 包（缺 `client.conf` 时 niri 的 anland 音频
  引擎会启动失败，仅影响声音）。

---

## 2. mesa-kbase 编译安装要求

驱动来自 [Alhkxsj/mesa](https://github.com/Alhkxsj/mesa) 的 PanVK kbase 后端，
`producers/mesa-kbase/build.sh` 已把版本 **pin 在 commit
`94381072196483828655ae94a634c328a02da2dc`**（升级须先真机验证再改这一行；
安装时该 commit 会写进 `share/anland/mesa-kbase-revision.txt`）。

### 前置条件

- 当前用户对 `/dev/mali0` 有读写权限：设备节点属组 `droidspaces-gpu`，
  `sudo usermod -aG droidspaces-gpu <user>` 后必须**开新会话**（旧会话拉起的
  进程不带新组）。
- Droidspaces 容器配置里打开 **Anland Display** 与 GPU 访问开关并重启容器，
  确认容器内存在 `/run/display.sock` 与 `/dev/mali0`。

### 依赖（Debian 13 实测）

```sh
sudo apt-get build-dep -y mesa
sudo apt-get install -y llvm clang llvm-dev libclang-dev \
    libllvmspirvlib-19-dev libwayland-dev wayland-protocols
```

注意：trixie 上无版本的 `libllvmspirvlib-dev` 没有候选，必须用
`libllvmspirvlib-19-dev`。缺 `wayland-egl-backend` 等依赖时 meson 配置会直接失败，
先把依赖装齐再编，不要逐个试错。

### 编译与安装

```sh
cd producers/mesa-kbase
./build.sh --check     # 只验工具链与 LLVM/CLC，不编译
./build.sh --build     # 配置 + 编译（增量，勿随意 --clean）
sudo ./build.sh --install   # 安装到 /usr —— 必须 sudo，无 root 时脚本只编不装并在日志尾行提示
```

可选：`CC="ccache gcc" CXX="ccache g++"` 开 ccache 提速（首次启用需干净配置一次）；
`--no-llvm` 可改用发行版 mesa_clc，风险更低、速度更快。

### 安装后检查（ICD 目录）

`/usr/share/vulkan/icd.d/` 里只能留 kbase 的 ICD（软件 Vulkan 可另留 lvp）：

```
panfrost_kbase_icd.aarch64.json   # 必须有，GPU 档位靠它
lvp_icd.aarch64.json              # 可选，软件 Vulkan 回退
```

其余发行版 ICD 留在目录里会让 `vulkaninfo` 报 `VK_ERROR_INCOMPATIBLE_DRIVER`。
特别注意：`apt-get install --reinstall mesa-vulkan-drivers` 会把发行版 ICD 全部
装回，装完必须重新清理。验证：

```sh
PANVK_KBASE_DEVICE=/dev/mali0 \
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/panfrost_kbase_icd.aarch64.json \
vulkaninfo | grep -A2 'deviceName'
```

---

## 3. 代码重构情况

原则：**冻结 V3 线协议 ABI 与骁龙（Adreno/kgsl）行为**；五个阶段各自独立成
PR、可单独合并与回滚；行为变更与纯搬移分开提交。

| 阶段 | 内容 | PR |
|---|---|---|
| 0 | 回归网：producer 会话冒烟测试（CTest）、shellcheck 基线（238 条）、CI 新增 build-host（Debug）与 shell-tests 两个 job | #1 |
| 1 | 新增 `common/fdpass` 作为全仓唯一的 SCM_RIGHTS 实现，socket_utils 与 producer 改为委托；mesa-kbase 默认 ref 固定到上述 commit；gpu-profile 探测结果缓存 | #2 |
| 2 | 852 行的 `display_producer.c` 按职责拆为 session/input/output/present 四个单元 + `display_ctx_internal.h`；fd 接收统一走 `fdpass_recv_flags`；输入帧改为 ctx 常驻缓冲（只增不减） | #3 |
| — | 真机小修：niri 构建脚本默认装依赖（`ANLAND_WITH_DEPS=1`）、`niri.sh` 自动创建 XDG_RUNTIME_DIR、去掉 `ANLAND_START_NIRI=YES` 拦截 | #4 |
| 3 | 新增 `common/framing` 统一线协议帧格式（daemon 全量、consumer/producer 部分切换，线格式字节不变）；pacing 均值改 EMA（α=1/64）+ 双段滑动窗口 worst + `ANLAND_PACING_EXPORT` 可选导出 | #5 |
| 4 | JNI 释放路径统一（抽出 stop/teardown/release 共享 helper，修掉 nativeStart 不停事件线程的漂移）；gpu-profile 新增 `ANLAND_GPU_HAS_GBM` 能力标志（可预置覆盖） | #6 |
| 修复 | gpu-profile 探测缓存以空字符串为键、天玑真机永远探测不到 mali0 的回归（独立 `_ANLAND_GPU_PROBED` 标志 + 空 root 回归用例） | #7 |
| 修复 | 黑屏根因：consumer 的 `try_exit_fallback` 经 framing 读帧头时传 NULL 出参，被 fdpass 强制非空拒绝，consumer 永远退不出 fallback 模式——fdpass 改为接受 NULL `fds_received` + 回归用例 | #8 |

刻意保留的设计：`anland_scene_legacy` 是 `anland_present` 在用的呈现 transport，
不是死代码；输入事件不在 C 层做 MOVE 合并——Android 侧逐历史采样应用加速度曲线，
合并会改变指针手感并破坏数位笔保真。

### 当前测试状态

- CTest **7 项**（fdpass、framing、pacing、producer 会话冒烟等），CI 用 Debug
  构建（Release 会把测试依赖的断言编掉）；
- shell 测试 **80 项**（gpu-profile 39 + launcher-integration 41）；
- ShellCheck 以 238 条为基线、只许降不许升；
- CI（Build APK and Daemon）含 build-host、shell-tests、build-daemon 与
  build-apk 矩阵（assemblePlainRelease / assembleTracyRelease）。

更细的适配说明见 `CHANGES-dimensity.md` 与 `doc/MediaTek.md`，重构方案原文见
仓库历史文档。
