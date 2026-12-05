#!/usr/bin/env bash
#
# x11-wayland-env.sh — make GUI applications prefer their native Wayland
# backend when running under anland/KWin/niri/Mutter.
#
# On MediaTek (mali-kbase) there is no DRM render node, so Xwayland cannot
# offer DRI3 and X11 applications fall back to software rendering. The only
# GPU path for them is to bypass X11 entirely and use the toolkit's Wayland
# backend, which drives PanVK/Zink directly.
#
# Usage (opt-in, from the desktop shell):
#   . producers/common/startup/x11-wayland-env.sh
#   # or force it on for a mali-kbase session:
#   ANLAND_X11_WAYLAND_PREFER=1 . producers/common/startup/x11-wayland-env.sh
#
# The helper is deliberately opt-in: it changes environment variables that
# affect every GUI program launched from the shell, so let the user decide.
# With ANLAND_X11_WAYLAND_PREFER unset it only prints a hint once.

_anland_x11_wayland_should_apply() {
    [[ ${ANLAND_X11_WAYLAND_PREFER:-0} == 1 ]] && return 0
    [[ ${ANLAND_GPU_PROFILE:-} == mali-kbase ]] && return 0
    return 1
}

if ! _anland_x11_wayland_should_apply; then
    printf 'x11-wayland-env: set ANLAND_X11_WAYLAND_PREFER=1 before sourcing to apply.\n' >&2
    # shellcheck disable=SC2317
    return 0 2>/dev/null || exit 0
fi

# Toolkits with a native Wayland backend: prefer it for GPU rendering.
export SDL_VIDEODRIVER=${SDL_VIDEODRIVER:-wayland}
export GDK_BACKEND=${GDK_BACKEND:-wayland,11}
export QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-wayland}
export EGL_PLATFORM=${EGL_PLATFORM:-wayland}
export XDG_SESSION_TYPE=${XDG_SESSION_TYPE:-wayland}

# Java AWT: avoid blank windows under rootless Xwayland.
export _JAVA_AWT_WM_NONREPARENTING=${_JAVA_AWT_WM_NONREPARENTING:-1}

# Benchmarks such as vkmark auto-select XCB when DISPLAY is set, which then
# fails with "DRI3 not available" on kbase (no render node). If this shell has
# a Wayland compositor, point benchmarks at it explicitly.
if [[ -S ${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/${WAYLAND_DISPLAY:-wayland-1} ]]; then
    export WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-wayland-1}
fi

printf 'x11-wayland-env: applied native Wayland backends (GPU path on kbase).\n' >&2
