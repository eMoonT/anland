# 编译 Android 端 APK 的环境要求

`consumers/anland_v5/android_consumer` 是唯一需要 Android 工具链的组件；
daemon 和 producer 用普通 CMake 构建。

## 版本清单（来自 `app/build.gradle` 与 CI）

| 组件 | 版本 | 来源 |
|---|---|---|
| JDK | **17** | CI `setup-java` temurin 17 |
| Gradle | **8.11.1** | `gradle/wrapper/gradle-wrapper.properties` |
| Android Gradle Plugin | **8.7.0** | 根 `build.gradle` |
| compileSdk / targetSdk | **36** | `app/build.gradle` |
| minSdk | **30** | 同上（Android 11+） |
| NDK | **29.0.13113456** | `ndkVersion` |
| build-tools | **34.0.0** | CI |
| CMake | ≥ **3.18** | `jni/CMakeLists.txt` |
| ABI | 仅 **arm64-v8a** | `abiFilters` |

## 安装方式

### 方式 A：Android Studio（最省事）

装最新版 Android Studio，用 SDK Manager 勾选：

- Android SDK Platform 36
- Android SDK Build-Tools 34.0.0
- NDK (Side by side) 29.0.13113456
- CMake 3.22.1 或更新

打开 `consumers/anland_v5/android_consumer` 直接 Build。

### 方式 B：命令行（Arch）

```sh
# JDK 17
sudo pacman -S jdk17-openjdk

# 命令行工具（不装整包 Studio）
mkdir -p ~/android-sdk/cmdline-tools
cd ~/android-sdk/cmdline-tools
wget https://dl.google.com/android/repository/commandlinetools-linux-11076708_latest.zip
unzip commandlinetools-linux-*.zip && mv cmdline-tools latest

export ANDROID_HOME=$HOME/android-sdk
export PATH=$ANDROID_HOME/cmdline-tools/latest/bin:$ANDROID_HOME/platform-tools:$PATH

sdkmanager --licenses
sdkmanager "platform-tools" "platforms;android-36" \
           "build-tools;34.0.0" "ndk;29.0.13113456" "cmake;3.22.1"
```

### 方式 C：命令行（Debian/Ubuntu，与 CI 一致）

```sh
sudo apt install openjdk-17-jdk unzip wget
# 同上装 cmdline-tools 与 sdkmanager 包
```

## 构建

```sh
cd consumers/anland_v5/android_consumer
export ANDROID_HOME=$HOME/android-sdk

# 生成 debug keystore（只需一次；release 变体也要签名）
mkdir -p ~/.android
keytool -genkeypair -v -keystore ~/.android/debug.keystore \
  -storepass android -alias androiddebugkey -keypass android \
  -keyalg RSA -keysize 2048 -validity 10000 \
  -dname "CN=Android Debug, O=Android, C=US" -noprompt

chmod +x gradlew
./gradlew assemblePlainRelease \
  -Pandroid.injected.signing.store.file="$HOME/.android/debug.keystore" \
  -Pandroid.injected.signing.store.password=android \
  -Pandroid.injected.signing.key.alias=androiddebugkey \
  -Pandroid.injected.signing.key.password=android
```

产物：

```
app/build/outputs/apk/plain/release/app-plain-release.apk
```

两个 flavor：

| 任务 | 产物 | 用途 |
|---|---|---|
| `assemblePlainRelease` | `plain/release/` | 日常使用，体积小 |
| `assembleTracyRelease` | `tracy/release/` | 带 Tracy 性能分析，多 INTERNET 权限 |

## aarch64 主机：官方 NDK 跑不了（先看这一节）

Google 的 NDK 只提供 **x86_64 Linux 主机**版本，没有 `linux-aarch64`：

```sh
# 官方下载地址里不存在 aarch64 包
curl -I https://dl.google.com/android/repository/android-ndk-r29-linux-aarch64.zip
# -> 404
```

所以在 Arch Linux ARM 上，`sdkmanager "ndk;29.0.13113456"` 装下来的
`prebuilt/linux-x86_64/bin/clang` 无法执行，报：

```
cannot execute binary file: Exec format error
```

SDK 里也有同样的坑：`aapt2`（资源编译）在 AGP 8.7 里只有
`linux` / `osx` / `windows` 三个 classifier，没有 `linux-aarch64`
（`.../aapt2/8.7.0-12006047/aapt2-8.7.0-12006047-linux-aarch64.jar` 返回 404）。
所以即使不写 C 代码、只用 SDK，aarch64 Linux 主机也会在资源处理阶段失败。
本机构建要把 NDK 和 aapt2 一起交给 qemu。

三条可行路线：

### 路线 1：用仓库自带的 GitHub Actions（最省事）

`.github/workflows/build.yml` 在任意分支 push 时都会构建两个 APK 并上传
artifact，不需要本机装 NDK。推到你自己的 fork：

```sh
git push origin dimensity-mali
```

然后在 `https://github.com/<你>/anland/actions` 里下载
`anland-v5` / `anland-v5-tracy` 两个产物。

### 路线 2：qemu-user-static 运行 x86_64 NDK

让内核用 binfmt 把 x86_64 二进制交给 qemu 执行，编译能用但明显变慢：

```sh
yay -S qemu-user-static-bin        # 或 qemu-user-static + binfmt 注册
# 确认已注册
ls /proc/sys/fs/binfmt_misc/ | grep -i qemu
# 测试
$ANDROID_HOME/ndk/29.0.13113456/toolchains/llvm/prebuilt/linux-x86_64/bin/clang --version
```

### 路线 3：社区 aarch64 NDK

Termux 维护了一套 aarch64 原生 NDK，但只适配 Termux 自己的 prefix，
和 Arch 的 glibc 环境不通用。要在 Arch 上用需要自己重建，成本高于路线 1。

## aarch64 主机：不要用 SDK 自带的 CMake

`cmake;3.22.1` 这类 SDK 包**只有 x86_64 版本**。在 Arch Linux ARM 上会报：

```
/home/emoon/android-sdk/cmake/3.22.1/bin/cmake: cannot execute binary file
```

改用系统 CMake：

```sh
sudo pacman -S cmake ninja          # 版本 ≥ 3.18 即可
sdkmanager --uninstall "cmake;3.22.1"   # 删掉 x86_64 的那份
```

然后让 Gradle 指向系统 CMake，在
`consumers/anland_v5/android_consumer/local.properties` 里加一行：

```properties
cmake.dir=/usr
```

`local.properties` 不进版本库，属于本机配置。也可以用环境变量临时覆盖：

```sh
ANDROID_CMAKE_DIR=/usr ./gradlew assemblePlainRelease ...
```

`ninja` 必须能被找到（AGP 会调用它），装好后确认：

```sh
which cmake ninja && cmake --version | head -1
```

## 两个容易踩的坑

**1. Tracy 需要联网克隆**

`jni/CMakeLists.txt` 在 configure 阶段用 `FetchContent` 拉
`github.com/wolfpld/tracy`（v0.14.0）。`plain` flavor 也走这段代码，
只是编译时 `ANLAND_TRACY=OFF`。国内网络建议先设代理，否则 CMake 卡住：

```sh
export https_proxy=http://127.0.0.1:7890
```

**2. versionCode 来自 git**

`app/build.gradle` 用 `git rev-list --count HEAD` 当 `versionCode`，
`git describe --tags` 当 `versionName`。浅克隆会让 versionCode 恒为 1，
导致覆盖安装失败。用完整历史克隆：

```sh
git clone https://github.com/eMoonT/anland.git   # 不要 --depth 1
```

从 tarball 构建时这些值会退化为 `unknown`/`1`，能编译但版本号不对。

## 只改 C 代码时的快速路径

如果只改了 `native_consumer.c`（比如这次的 `pick_dmabuf_fd`），
不用重新走完整 Gradle 流程，直接编 so 验证语法：

```sh
NDK=$ANDROID_HOME/ndk/29.0.13113456
$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang \
  -fsyntax-only -I. consumers/anland_v5/android_consumer/app/src/main/jni/native_consumer.c
```

完整 APK 仍需 Gradle，因为要打包 native 库、资源和清单。
