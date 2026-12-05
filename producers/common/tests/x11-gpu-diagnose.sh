#!/usr/bin/env bash
# shellcheck disable=SC2009
#
# x11-gpu-diagnose.sh — report why X11 applications cannot use the GPU on
# this device, and which of the known workarounds apply.
#
# Run inside the same chroot/container as the compositor:
#   producers/common/tests/x11-gpu-diagnose.sh
#
# It only reads files and queries X/Wayland state; nothing is installed or
# modified. See doc/X11-DRI3.md for the full analysis.
set -uo pipefail

HERE=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)

say() { printf '\n== %s ==\n' "$*"; }
have() { command -v "$1" >/dev/null 2>&1; }

say 'environment'
for v in ANLAND_GPU_PROFILE DISPLAY WAYLAND_DISPLAY XDG_SESSION_TYPE \
    MESA_LOADER_DRIVER_OVERRIDE GALLIUM_DRIVER LIBGL_ALWAYS_SOFTWARE \
    VK_DRIVER_FILES PANVK_KBASE_DRI3 PANVK_KBASE_DEVICE \
    XWAYLAND_GBM_DEVICE WLR_RENDERER_ALLOW_SOFTWARE; do
    printf '%-32s %s\n' "$v" "${!v:-<unset>}"
done

say 'X11 server processes'
ps -eo pid,comm,args 2>/dev/null | grep -E 'Xwayland|xwayland-satellite|Xorg|Xvfb' | grep -v grep || echo 'none'

say 'DRI3 extension (needs a running DISPLAY)'
if [[ -n ${DISPLAY:-} ]] && have xdpyinfo; then
    xdpyinfo -display "$DISPLAY" 2>/dev/null | grep -iE 'DRI3|Present|GLX|number of extensions' || echo 'query failed'
else
    echo 'DISPLAY unset or xdpyinfo missing; start an X11 session and rerun'
fi

say 'GLX renderer (needs a running DISPLAY)'
if [[ -n ${DISPLAY:-} ]] && have glxinfo; then
    glxinfo -B 2>/dev/null | grep -iE 'renderer|direct rendering|OpenGL version' || echo 'query failed'
else
    echo 'DISPLAY unset or glxinfo missing'
fi

say 'GPU device nodes'
for n in /dev/mali0 /dev/kgsl-3d0 /dev/dri/renderD128 /dev/dma_heap/system; do
    [[ -e $n ]] && ls -l "$n" || printf '%s missing\n' "$n"
done

say 'DRM render nodes present'
found=0
for n in /dev/dri/renderD*; do
    [[ -e $n ]] || continue
    ls -l "$n"
    found=1
done
[[ $found == 1 ]] || echo 'no /dev/dri/renderD* — Xwayland GBM/glamor cannot initialise'

say 'Wayland apps — native backend is the only GPU path on kbase'
cat <<'EOF'
  SDL2          SDL_VIDEODRIVER=wayland
  GTK3/4        GDK_BACKEND=wayland
  Qt5           QT_QPA_PLATFORM=wayland
  Qt6           QT_QPA_PLATFORM=wayland
  EGL apps      EGL_PLATFORM=wayland
  Godot         --display-driver wayland / --rendering-driver vulkan
  Blender       use a Wayland-enabled build (Flatpak), not the Debian X11 build
EOF
if [[ -r $HERE/../startup/x11-wayland-env.sh ]]; then
    echo
    echo 'Helper available: source producers/common/startup/x11-wayland-env.sh'
    echo 'to export the above for GUI applications launched from this shell.'
fi

say 'verdict'
if [[ ${ANLAND_GPU_PROFILE:-} == mali-kbase ]]; then
    cat <<'EOF'
  mali-kbase profile: no DRM render node. Xwayland DRI3/glamor cannot be
  brought up with the current Mesa (no kbase GBM backend). X11 applications
  will use software rendering. Use a native Wayland backend above for GPU.
EOF
elif [[ ${ANLAND_GPU_PROFILE:-} == adreno-kgsl ]]; then
    cat <<'EOF'
  adreno-kgsl profile: a render node should exist; Xwayland DRI3 can work.
  If DRI3 is still missing, check /dev/dri/renderD128 and
  XWAYLAND_GBM_DEVICE.
EOF
else
    echo '  GPU profile not applied; source gpu-profile.sh and anland_gpu_apply first.'
fi
