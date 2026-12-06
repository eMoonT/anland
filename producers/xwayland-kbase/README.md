# xwayland-kbase for anland

Builds and packages [eMoonT/xwayland-kbase](https://github.com/eMoonT/xwayland-kbase):
an Xwayland whose DRI3 provider wraps client dma-bufs directly instead of
going through GBM/DRM, for devices whose GPU is only reachable as
`/dev/mali0` (Dimensity 9400+ / Mali-G925 in the anland stack). X11 clients
then present GPU-rendered frames through xwayland-satellite and niri with
**zero changes to anland itself** — satellite simply launches this
Xwayland instead of the distro one.

Verified on device (2026-12-06): glmark2-es2 animating through the full
satellite → niri → Anland chain, vkcube, Godot 4.3 editor and runtime
(X11 + Vulkan), GLX via zink. Chromium is the known holdout: its GPU
process loses the PanVK device over X11 (a mesa-kbase WSI issue, not this
server); use `producers/common/startup/chrome-wayland.sh` for Chromium.

## Usage

Prebuilt: the xwayland-kbase repo's CI builds the .deb on an arm64
runner and attaches it to its GitHub Releases. On the device:

```sh
./build.sh --download       # fetch + install the released .deb
```

Or build from the pinned source yourself:

```sh
./build.sh --check          # tools + build dependencies
./build.sh --build          # fetch (pinned tarball), compile, stage
./build.sh --install        # install the staged tree under /usr
./build.sh --package deb    # .deb of the staged tree
```

For Arch, `./build.sh --build` then use `Arch_v5/PKGBUILD` (makepkg)
against the staged tree.

Build dependencies (Debian 13): `meson ninja-build pkg-config patch
libxkbfile-dev libxfont-dev libxcvt-dev libxshmfence-dev libxau-dev
libxdmcp-dev libfontenc-dev x11proto-dev libdrm-dev libpixman-1-dev
libxml2-dev libffi-dev libexpat1-dev wayland-protocols mesa-common-dev`
(the last one provides `dri.pc`; without it the build silently has no
GLX and Blender fails with "GLX_ARB_create_context not available").

## Install layout and activation

```
/usr/lib/anland/xwayland-kbase/
├── Xwayland.bin        the patched server
├── deps/lib/           private libs the build produced (newer libwayland)
└── bin/Xwayland        launcher script (files/Xwayland)
```

Nothing replaces the distro `/usr/bin/Xwayland`. The launcher takes
effect when its directory is ahead of `/usr/bin` in the PATH of the
process that starts the compositor — satellite resolves `Xwayland`
through PATH. In `producers/common/startup/niri.sh` (or your session
startup), before launching niri:

```sh
export PATH="/usr/lib/anland/xwayland-kbase/bin:$PATH"
```

## Launcher behaviour (optimisations over the raw xwayland-kbase build)

* Sets the device-proven defaults: `XWL_DMABUF_PASSTHROUGH=1`,
  `XWL_KBASE_NO_FLIP=1` (Present copy path — satellite never releases
  flipped dma-buf buffers, which starves clients), bundled-lib
  `LD_LIBRARY_PATH`.
* `XWL_KBASE_DEVICE` follows `PANVK_KBASE_DEVICE` from gpu-profile
  instead of hardcoding `/dev/mali0`.
* Under `ANLAND_GPU_PROFILE=software`, or with `XWL_KBASE_DISABLE=1`,
  it execs the distro Xwayland — passthrough is pointless without the
  GPU profile.
* `XWL_KBASE_ALLOW_FLIP=1` opts back into flip presentation, for the
  day satellite's buffer-release semantics change.

The pinned upstream revision lives at the top of `build.sh` (`REF`);
bump it only after on-device verification, like mesa-kbase.
