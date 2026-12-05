# 用 systemd 管理 Anland niri 会话

`startup.sh` 只做三件事：检查 Anland socket、套用 GPU profile 与环境、
`exec` 合成器。它天然适合 `Type=exec` 的服务，因此可以交给 systemd 托管，
获得开机自启、崩溃重启、`journalctl` 日志和 `systemctl stop` 干净退出。

单元文件：`producers/niri/Arch_v5/anland-niri@.service`（模板，实例名是用户名）。

## 1. 前提：容器里 systemd 必须是 PID 1

```sh
ps -p 1 -o comm=          # 期望输出 systemd
ls -d /run/systemd/system # 必须存在
systemctl is-system-running
```

proot 容器（`proot-distro`、Termux 里的 proot）**不满足**：没有 PID 1 语义，
`/sys/fs/cgroup` 不可用，`systemctl` 会报 "System has not been booted with
systemd as init system"。这种环境请直接看第 5 节的替代方案。

能跑真正 init 的容器（Droidspaces、chroot + PID namespace、LXC 等）满足前提。

## 2. 安装

```sh
# 启动器（startup.sh 通过 $0 的相对路径找不到 gpu-profile.sh 时会查这里）
sudo install -Dm755 producers/niri/Arch_v5/startup.sh /usr/local/bin/anland-niri-start
sudo install -Dm644 producers/common/startup/gpu-profile.sh /usr/lib/anland/gpu-profile.sh

# 单元
sudo install -Dm644 producers/niri/Arch_v5/anland-niri@.service \
     /etc/systemd/system/anland-niri@.service

sudo systemctl daemon-reload
```

`startup.sh` 还会检查两个依赖，缺了会在日志里直说：

- `/usr/bin/niri-anland`（`niri-anland` 包）
- `xwayland-satellite`（在 `PATH` 里）

## 3. 启动与自启

```sh
# 立即启动（把 emoon 换成你的用户名）
sudo systemctl start anland-niri@emoon.service

# 开机自启
sudo systemctl enable anland-niri@emoon.service

# 两者一起
sudo systemctl enable --now anland-niri@emoon.service
```

`enable` 是**显式 opt-in**——包不会替你创建这个符号链接。这和仓库里
"运行启动脚本本身就是 opt-in" 的约定一致：装上包不会自动接管你的会话。

## 4. 查看状态与日志

```sh
systemctl status anland-niri@emoon.service
journalctl -u anland-niri@emoon.service -f
journalctl -u anland-niri@emoon.service -b --no-pager | tail -50
```

停止：

```sh
sudo systemctl stop anland-niri@emoon.service
```

## 5. 单元做了什么

| 项 | 说明 |
|---|---|
| `Type=exec` | 启动器 `exec` 合成器，systemd 直接跟踪合成器进程 |
| `User=%i` | 以实例名对应的用户运行，systemd 自动设置 `HOME`/`USER`/`SHELL` |
| `ExecStartPre` | 最多等 60 秒 `/run/display.sock`，避免开机时抢在 Android 侧 consumer 之前 |
| `dbus-run-session` | 容器里通常没有 logind，会话总线得自己起；否则 GUI 应用拿不到 `DBUS_SESSION_BUS_ADDRESS` |
| `Restart=on-failure` | 崩溃自动重启；正常退出（用户主动关会话）不重启 |
| `StartLimitBurst=3` | 启动器检测到"已有会话占用"时会 `exit 1`，这个上限防止无限重启 |
| `TimeoutStopSec=15` | 给合成器时间释放 DRM / Anland 资源再 `SIGKILL` |

`XDG_RUNTIME_DIR` 由启动器自己处理（创建 `/run/user/<uid>`，失败则回退
`~/.anland/runtime`），所以没有 logind 也能起来。

## 6. systemd 不可用时（proot）

proot 里没有 PID 1，`systemctl` 无法工作。等价的托管效果用一层看护脚本实现：

```sh
#!/bin/sh
# ~/.local/bin/anland-supervise
LOG="$HOME/.anland/niri.log"
mkdir -p "$HOME/.anland"
while :; do
    /usr/local/bin/anland-niri-start >>"$LOG" 2>&1
    rc=$?
    [ "$rc" -eq 0 ] && break          # 正常退出就不再拉起
    echo "[supervise] exited $rc, restarting in 3s" >>"$LOG"
    sleep 3
done
```

开机自启交给容器/Android 侧（Droidspaces 的启动命令、Termux:Boot、Magisk
`service.d` 脚本），由它来执行这个看护脚本。

## 7. 排障：服务是 active (running) 但黑屏

最典型的表现是 `systemctl status` 一切正常、journal 里也没有明显错误，
但屏幕全黑。看 niri 的日志会发现：

```
ZINK: vkEnumeratePhysicalDevices failed (VK_ERROR_INITIALIZATION_FAILED)
ZINK: failed to choose pdev
egl: failed to create dri2 screen
ERROR niri::backend::anland: anland: error initializing renderer: ...
WARN  niri::handlers::layer_shell: no output for new layer surface, closing
```

链路是：渲染器初始化失败 → `AnlandBackend::init()` 直接 `return` →
`add_output()` 不执行 → 零输出 → 黑屏。**没有输出**是判断依据。

### 原因：补充组丢失

容器通常用某个组来开放 GPU 节点：

```
crw-rw---- 1 root droidspaces-gpu 10, 287 /dev/mali0
```

交互 shell 里这个组是有的，但 systemd 用 `User=` 启动时只设置主组，
补充组不会自动带上：

```sh
grep Groups /proc/$(pgrep -u <user> -x niri-anland)/status
# Groups:            ← 空的，说明没有 droidspaces-gpu
```

进程打不开 `/dev/mali0`，PanVK 初始化失败，于是黑屏。

### 修复

```sh
ls -l /dev/mali0          # 看设备属于哪个组
sudo systemctl edit anland-niri@<user>
```

```ini
[Service]
SupplementaryGroups=droidspaces-gpu
```

```sh
sudo systemctl restart anland-niri@<user>
grep Groups /proc/$(pgrep -u <user> -x niri-anland)/status   # 应能看到该组
```

组名写错会让单元启动失败（systemd 要求组必须存在），所以按 `ls -l` 的实际
组名填。不同容器的组名不同（`droidspaces-gpu`、`render`、`video`、`gpu` 等）。

### 另一个相关点

如果手动启动正常而服务不正常，还要确认 Vulkan ICD 变量。启动器会同时设置
`VK_DRIVER_FILES`（新名）和 `VK_ICD_FILENAMES`（旧名），因为不同版本的
Vulkan loader 认的名字不同：

```sh
tr '\0' '\n' < /proc/$(pgrep -u <user> -x niri-anland)/environ | grep VK_
```

两个都在才是对的。

## 8. 与手动启动的差异

- 环境变量不再继承你的交互 shell：`PATH`、`DISPLAY` 等都按单元定义来。
  启动器本身会 `unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET`，所以嵌套
  误判的问题不存在。
- GUI 应用拿到的会话总线由 `dbus-run-session` 提供，和登录 shell 的不是
  同一个。需要跨会话通信时，把应用也放进同一个单元或用 `systemctl --user`。
- 日志从终端转到 journal，用 `journalctl -u` 看。
