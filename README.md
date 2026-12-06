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
| 基础 Arch Linux 复测（2026-12-07） | mesa-kbase 枚举正常；xwayland-kbase 经 satellite 以 DRI3 直通出画（glmark2-es2 动画、vkcube 正常） |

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
  发行版 Vulkan ICD 一并装回（见第 3 节的 ICD 注意事项）。
- **音频**需要容器里装 `pipewire` 包（缺 `client.conf` 时 niri 的 anland 音频
  引擎会启动失败，仅影响声音）。

---

## 2. 一键安装（install.sh）

仓库根目录的 `install.sh` 把下面各节的手动流程串成一条线：识别发行版
（`/etc/os-release` → producers 的 `<Distro>_v5` 变体与包管理器）→ 选择
合成器 → 安装编译依赖 → 依次构建安装 mesa-kbase、xwayland-kbase、所选
合成器 → 装后配置。每步有 `[n/m]` 进度与耗时，输出实时显示并留日志在
`~/.cache/anland-install/logs/`。

```sh
./install.sh              # 交互式：菜单选合成器、逐步确认
./install.sh --dry-run    # 只打印计划，不改系统
./install.sh --yes        # 非交互，全用默认（niri + xwayland 发行包）
./install.sh --compositor kde --xwayland build --extras
```

选项：`--compositor <名>`、`--xwayland download|build`（默认 download，
拉 xwayland-kbase 仓库的发行包，省一次 xserver 编译）、
`--extras/--no-extras`、`--skip mesa,xwayland,compositor,system,extras`。

装后配置由脚本直接完成：把当前用户加入 `/dev/mali0` 的属组、Arch 上补
`vulkan-swraster` 软件回退、把环境变量写入 `/etc/profile.d/anland-kbase.sh`
并在结尾打印。`--extras` 额外安装 niri 的 systemd 单元（按
`doc/Systemd-Startup.md` 的装法，并把单元里的 `SupplementaryGroups` 按
`/dev/mali0` 的属组直接填好——systemd 只带主组，不填则服务里打不开
GPU 节点、黑屏但单元显示 running）与 Chromium 的 PanVK 参数
（`/etc/chromium.d/`）。

注意事项（不用脚本、手动装时同样成立）：

- 设备（Droidspaces 容器）上 git 全量克隆的长 pack 流会被手机 VPN 隧道
  掐断，克隆一律加 `--depth 1`，需要历史用 `fetch --deepen` 分段加深；
  各 build.sh 拉源码改走 tarball 也是这个原因。
- 组权限只对新会话生效：`usermod` 加组后，从旧会话拉起的合成器仍无权
  打开 `/dev/mali0`（表现为枚举失败或黑屏），重启会话再验证。

---

## 3. mesa-kbase 编译安装要求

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

### 依赖（Arch 实测）

```sh
sudo pacman -S --needed meson ninja pkgconf git python-mako python-yaml \
    llvm clang spirv-llvm-translator wayland wayland-protocols \
    libdrm libxkbcommon
```

编译与安装命令与 Debian 相同。软件 Vulkan 回退在 Arch 上单独装
`vulkan-swraster` 包即可，只带回 lvp 一个 ICD，不会像 Debian 重装
mesa-vulkan-drivers 那样把发行版 ICD 全带回来。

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
装回，装完必须重新清理。

另一个必踩的坑是**环境变量必须成对**：只设 `PANVK_KBASE_DEVICE` 而不设
`PAN_KMOD_RESTRICT_TO_BACKENDS=kbase` 时，fork 的设备选择
（`panvk_kbase_select_device`）判定为非法配置，`vkCreateInstance` 直接
`VK_ERROR_INITIALIZATION_FAILED`、枚举不到任何 GPU；两个都不设则走 DRM
枚举，在无 `/dev/dri` 的机器上同样零设备。gpu-profile.sh 会成对导出，
裸 shell 里手动验证时别只写前者。另外 `newgrp` 切换组会开新 shell、
丢掉 `/etc/profile.d` 注入的变量，验证请用登录 shell。验证：

```sh
PANVK_KBASE_DEVICE=/dev/mali0 PAN_KMOD_RESTRICT_TO_BACKENDS=kbase \
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/panfrost_kbase_icd.aarch64.json \
vulkaninfo | grep -A2 'deviceName'
```

---

## 4. xwayland-kbase 安装

```sh
cd producers/xwayland-kbase
./build.sh --download        # 拉取 eMoonT/xwayland-kbase 发行包并安装（推荐）
sudo ./build.sh --install    # 或源码构建安装（先 --check 验依赖）
```

安装布局 `/usr/lib/anland/xwayland-kbase`（`bin/Xwayland` 是启动器），
不覆盖发行版 `/usr/bin/Xwayland`。生效条件：启动合成器之前把该 bin
目录放到 PATH 最前——satellite 按名字找 `Xwayland` 来拉起。**装完必须
重启合成器会话**：旧会话里的 satellite 仍在用之前拉起的系统 Xwayland，
症状是 `xdpyinfo` 看不到 DRI3、glmark2 黑窗。

Arch 注意：发行包未签名，stock `pacman.conf` 的 SigLevel 会以
`package missing required signature` 拒收；`build.sh --download` 已内置
临时 pacman 配置（`LocalFileSigLevel=Optional`，不动 `/etc/pacman.conf`），
手动 `pacman -U` 时需同样的处理。此前用 `--install` 直接拷过文件时
pacman 会报文件冲突，加 `--overwrite '/usr/lib/anland/xwayland-kbase/*'`
让包接管即可。呈现默认走 Present 拷贝路径（启动器设
`XWL_KBASE_NO_FLIP=1`）：satellite 不释放 flip 的 dmabuf，flip 路径会
饿死客户端，不要开。

---

## 5. 代码重构情况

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
