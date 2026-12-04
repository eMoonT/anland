#!/usr/bin/env bash
#
# egl-diagnose.sh — collect what is needed to explain an EGL/Zink bring-up
# failure on a MediaTek (Mali kbase) or Adreno device.
#
# Run it inside the same chroot/container as the compositor:
#   producers/common/tests/egl-diagnose.sh
#   EGL_LOG_LEVEL=debug producers/common/tests/egl-diagnose.sh 2>&1 | tee egl.log
#
# It only reads files and calls EGL; nothing is installed or modified.
set -uo pipefail

HERE=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)

say() { printf '\n== %s ==\n' "$*"; }
have() { command -v "$1" >/dev/null 2>&1; }

say 'environment'
for v in ANLAND_GPU_PROFILE MESA_LOADER_DRIVER_OVERRIDE GALLIUM_DRIVER \
    VK_ICD_FILENAMES VK_DRIVER_FILES PANVK_KBASE_DEVICE \
    PAN_KMOD_RESTRICT_TO_BACKENDS LIBGL_ALWAYS_SOFTWARE \
    __EGL_VENDOR_LIBRARY_FILENAMES ANLAND_DRM_DEVICE; do
    printf '%-32s %s\n' "$v" "${!v:-<unset>}"
done

say 'identity and access'
id
for n in /dev/mali0 /dev/dma_heap/system; do
    if [[ -e $n ]]; then
        if [[ -r $n && -w $n ]]; then
            printf '%s: readable+writable\n' "$n"
        else
            printf '%s: PERMISSION DENIED for this user (group: %s)\n' "$n" \
                "$(stat -c %G "$n")"
        fi
    fi
done

say 'device nodes'
for n in /dev/mali0 /dev/dma_heap/system /dev/kgsl-3d0 /dev/dri/renderD128; do
    if [[ -e $n ]]; then
        ls -l "$n"
    else
        printf '%s missing\n' "$n"
    fi
done

say 'kernel driver'
if [[ -r /sys/class/misc/mali0/dev ]]; then
    printf 'mali0 misc dev: %s\n' "$(cat /sys/class/misc/mali0/dev)"
fi
for u in /sys/class/drm/renderD*/device/uevent; do
    [[ -r $u ]] && printf '%s: %s\n' "$u" "$(tr '\n' ' ' <"$u")"
done

say 'Vulkan ICDs'
for d in /usr/share/vulkan/icd.d /etc/vulkan/icd.d; do
    [[ -d $d ]] || continue
    for f in "$d"/*.json; do
        [[ -r $f ]] || continue
        printf '%s\n' "$f"
        sed -n 's/.*"library_path"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/  library_path = \1/p' "$f"
    done
done
printf 'selected: %s\n' "${VK_ICD_FILENAMES:-${VK_DRIVER_FILES:-<none>}}"

say 'PanVK library'
for f in /usr/lib/libvulkan_panfrost*.so* /usr/lib/*/libvulkan_panfrost*.so*; do
    [[ -e $f ]] || continue
    ls -l "$f"
    if [[ -L $f && ! -e $(readlink -f "$f") ]]; then
        echo "  DANGLING -> $(readlink "$f")"
    fi
done
ldd /usr/lib/libvulkan_panfrost_kbase.so 2>/dev/null | grep -E 'not found|gallium|vulkan' || true

say 'Gallium drivers (dri)'
for d in /usr/lib/dri /usr/lib/*/dri /usr/local/lib/dri; do
    [[ -d $d ]] || continue
    ls -l "$d"/zink_dri.so "$d"/panfrost_dri.so 2>/dev/null
    ldd "$d/libdril_dri.so" 2>/dev/null | grep -E 'not found|gallium|vulkan' || true
done
printf 'LIBGL_DRIVERS_PATH=%s\n' "${LIBGL_DRIVERS_PATH:-<unset>}"

say 'EGL / GLVND'
for f in /usr/lib/libEGL.so.1 /usr/lib/*/libEGL.so.1 \
    /usr/lib/libEGL_mesa.so.0 /usr/lib/*/libEGL_mesa.so.0; do
    [[ -e $f ]] || continue
    ls -l "$f"
    if [[ -L $f && ! -e $(readlink -f "$f") ]]; then
        echo "  DANGLING -> $(readlink "$f")"
    fi
done
ls -l /usr/share/glvnd/egl_vendor.d/*.json 2>/dev/null || echo 'no GLVND EGL vendor JSON'

say 'libgallium'
ls -l /usr/lib/libgallium*.so* /usr/lib/*/libgallium*.so* 2>/dev/null || echo 'libgallium not found'

say 'vulkaninfo'
if have vulkaninfo; then
    vulkaninfo --summary 2>&1 | sed -n '1,40p'
else
    echo 'vulkaninfo not installed (vulkan-tools)'
fi

probe_egl() {
    printf 'MESA_LOADER_DRIVER_OVERRIDE=%s GALLIUM_DRIVER=%s\n' \
        "${MESA_LOADER_DRIVER_OVERRIDE:-<unset>}" "${GALLIUM_DRIVER:-<unset>}"
    python3 - <<'PY' 2>&1 || true
import ctypes, sys

EGL_PLATFORM_SURFACELESS_MESA = 0x31DD
try:
    egl = ctypes.CDLL("libEGL.so.1")
except OSError as exc:
    print("libEGL.so.1: cannot load:", exc)
    sys.exit(2)

egl.eglGetProcAddress.restype = ctypes.c_void_p
egl.eglGetProcAddress.argtypes = [ctypes.c_char_p]
addr = egl.eglGetProcAddress(b"eglGetPlatformDisplayEXT")
if not addr:
    print("eglGetPlatformDisplayEXT: not available")
    sys.exit(3)

proto = ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.c_uint, ctypes.c_void_p, ctypes.c_void_p)
dpy = proto(addr)(EGL_PLATFORM_SURFACELESS_MESA, None, None)
print("eglGetPlatformDisplayEXT(surfaceless) ->", hex(dpy) if dpy else "NULL")

egl.eglInitialize.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int)]
egl.eglInitialize.restype = ctypes.c_uint
egl.eglGetError.restype = ctypes.c_int
maj = ctypes.c_int()
min_ = ctypes.c_int()
ok = egl.eglInitialize(ctypes.c_void_p(dpy), ctypes.byref(maj), ctypes.byref(min_))
print("eglInitialize ->", bool(ok), f"{maj.value}.{min_.value}",
      "eglGetError=0x%x" % egl.eglGetError())
PY
}

say 'EGL surfaceless probe (current environment)'
probe_egl

# Repeat with the launcher environment: without MESA_LOADER_DRIVER_OVERRIDE=zink
# EGL picks the default Gallium driver, which on a kbase SoC has no DRM node.
if [[ -r $HERE/../startup/gpu-profile.sh ]]; then
    say 'EGL surfaceless probe (launcher environment: gpu-profile.sh)'
    # shellcheck source=/dev/null
    . "$HERE/../startup/gpu-profile.sh"
    ANLAND_GPU_QUIET=1 anland_gpu_apply >/dev/null 2>&1 || true
    probe_egl
fi

say 'hints'
cat <<'EOF'
- eglInitialize false + 0x3001 (EGL_NOT_INITIALIZED) usually means the DRI
  driver could not be loaded: check zink_dri.so above and rerun with
  EGL_LOG_LEVEL=debug LIBGL_DEBUG=verbose.
- If zink_dri.so exists but Vulkan has no Mali device, PanVK did not load:
  check the ICD library_path and `vulkaninfo --summary`.
- /dev/mali0 must be readable and writable by the compositor user.
- A distro mesa may still provide libEGL.so.1; set
  __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json
  to force the Mesa vendor library.
EOF
