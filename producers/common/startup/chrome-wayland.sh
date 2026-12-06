#!/usr/bin/env bash
#
# chrome-wayland.sh — run Chromium on the Wayland/PanVK path instead of X11.
#
# On mali-kbase there is no DRM render node, so Xwayland offers no DRI3 and
# Chromium launched against X11 prints "DRI3 not available" and composites in
# software. Chromium has a native Wayland backend, which drives PanVK (through
# Zink for GL) directly and never touches DRI3.
#
# Usage:
#   chrome-wayland.sh [chromium options...]
#   CHROME_BIN=google-chrome-stable chrome-wayland.sh
set -euo pipefail

export WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-wayland-1}
export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
sock="$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY"
if [[ ! -S $sock ]]; then
    printf 'chrome-wayland: no Wayland socket at %s; start the compositor first.\n' "$sock" >&2
    exit 1
fi

# Reuse the anland GPU profile so VK_DRIVER_FILES / VK_ICD_FILENAMES and
# PANVK_KBASE_DEVICE are set even when the caller's environment lacks them.
# Without the ICD variables Chromium's Dawn reports "vkCreateInstance:
# Found no drivers".
_gpu_lib=
for _cand in "${ANLAND_GPU_LIB:-}" \
    /usr/lib/anland/gpu-profile.sh \
    "$(dirname -- "$0")/gpu-profile.sh" \
    "$(dirname -- "$0")/../../common/startup/gpu-profile.sh"; do
    if [[ -n $_cand && -r $_cand ]]; then _gpu_lib=$_cand; break; fi
done
if [[ -n $_gpu_lib ]]; then
    # shellcheck source=/dev/null
    . "$_gpu_lib"
    anland_gpu_apply >/dev/null
fi
unset _gpu_lib _cand

# --ozone-platform=wayland is the part that matters: it selects the Wayland
# backend instead of X11. The other two enable server-side decorations and the
# Wayland input-method protocol.
exec "${CHROME_BIN:-chromium}" \
    --ozone-platform=wayland \
    --enable-features=WaylandWindowDecorations \
    --enable-wayland-ime \
    "$@"
