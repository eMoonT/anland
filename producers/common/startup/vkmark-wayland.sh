#!/usr/bin/env bash
#
# vkmark-wayland.sh — run vkmark on the Wayland/PanVK path instead of X11/DRI3.
#
# On mali-kbase there is no DRM render node, so vkmark's xcb winsys fails with
# "DRI3 not available" and glXChooseFBConfig errors. This wrapper forces the
# Wayland winsys, which drives PanVK directly and is the only GPU path here.
#
# Usage:
#   vkmark-wayland.sh [vkmark options...]
#   e.g. vkmark-wayland.sh --present-mode mailbox --duration 10
set -euo pipefail

# A running compositor exports WAYLAND_DISPLAY to its children. If this shell
# is outside that session, fall back to the common niri socket name.
export WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-wayland-1}
export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
sock="$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY"
if [[ ! -S $sock ]]; then
    printf 'vkmark-wayland: no Wayland socket at %s; start the compositor first.\n' "$sock" >&2
    exit 1
fi

# Avoid the XCB winsys entirely: unset DISPLAY so vkmark's auto-detect cannot
# pick it, then force the Wayland plugin explicitly.
unset DISPLAY
exec vkmark --winsys wayland "$@"
