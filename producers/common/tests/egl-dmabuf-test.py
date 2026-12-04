#!/usr/bin/env python3
"""egl-dmabuf-test.py — check whether the surfaceless EGL driver can turn a
dma-buf into an EGLImage, which is what niri/KWin do for every consumer buffer.

Zink reports "couldn't allocate memory" right before "Failed to convert
between dmabuf and EGLImage"; Vulkan allocation itself works, so this isolates
the EGL side.

Usage:
  python3 egl-dmabuf-test.py [--width=3008] [--height=2120] [--modifier=0] [--format=AR24|AB24|XR24|XB24]
"""

import ctypes
import fcntl
import os
import struct
import sys

EGL_PLATFORM_SURFACELESS_MESA = 0x31DD
EGL_LINUX_DMA_BUF_EXT = 0x3270
EGL_LINUX_DRM_FOURCC_EXT = 0x3271
EGL_DMA_BUF_PLANE0_FD_EXT = 0x3272
EGL_DMA_BUF_PLANE0_OFFSET_EXT = 0x3273
EGL_DMA_BUF_PLANE0_PITCH_EXT = 0x3274
EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT = 0x3443
EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT = 0x3444
EGL_WIDTH = 0x3057
EGL_HEIGHT = 0x3056
EGL_NONE = 0x3038
EGL_NO_CONTEXT = 0
EGL_NO_IMAGE_KHR = 0
DRM_FORMAT_ARGB8888 = 0x34325241  # 'AR24'
DRM_FORMAT_ABGR8888 = 0x34324241  # 'AB24'
DRM_FORMAT_XBGR8888 = 0x34324258  # 'XB24'
DRM_FORMAT_XRGB8888 = 0x34325258  # 'XR24'
FORMATS = {
    "AR24": DRM_FORMAT_ARGB8888,
    "AB24": DRM_FORMAT_ABGR8888,
    "XR24": DRM_FORMAT_XRGB8888,
    "XB24": DRM_FORMAT_XBGR8888,
}
DMA_HEAP_IOCTL_ALLOC = 0xC0184800


def dma_heap_alloc(size):
    try:
        heap = os.open("/dev/dma_heap/system", os.O_RDWR)
    except OSError as exc:
        print(f"dma_heap unavailable: {exc}")
        return -1
    try:
        out = fcntl.ioctl(heap, DMA_HEAP_IOCTL_ALLOC, struct.pack("QIIQ", size, 0, 0, 0), True)
        _length, fd, _flags, _heap_flags = struct.unpack("QIIQ", out)
    finally:
        os.close(heap)
    return fd


def main(argv):
    width = 3008
    height = 2120
    modifier = 0
    fourcc = DRM_FORMAT_ARGB8888
    for arg in argv:
        if arg.startswith("--width="):
            width = int(arg.split("=", 1)[1])
        elif arg.startswith("--height="):
            height = int(arg.split("=", 1)[1])
        elif arg.startswith("--modifier="):
            modifier = int(arg.split("=", 1)[1], 0)
        elif arg.startswith("--format="):
            name = arg.split("=", 1)[1]
            if name not in FORMATS:
                print(f"unknown format {name}; use one of {', '.join(FORMATS)}")
                return 2
            fourcc = FORMATS[name]

    try:
        egl = ctypes.CDLL("libEGL.so.1")
    except OSError as exc:
        print(f"cannot load libEGL.so.1: {exc}")
        return 2

    egl.eglGetProcAddress.restype = ctypes.c_void_p
    egl.eglGetProcAddress.argtypes = [ctypes.c_char_p]
    egl.eglGetError.restype = ctypes.c_int

    get_platform = egl.eglGetProcAddress(b"eglGetPlatformDisplayEXT")
    create_image = egl.eglGetProcAddress(b"eglCreateImageKHR")
    if not get_platform or not create_image:
        print("missing eglGetPlatformDisplayEXT / eglCreateImageKHR")
        return 3

    display_proto = ctypes.CFUNCTYPE(
        ctypes.c_void_p, ctypes.c_uint, ctypes.c_void_p, ctypes.c_void_p
    )
    dpy = display_proto(get_platform)(EGL_PLATFORM_SURFACELESS_MESA, None, None)
    print(f"eglGetPlatformDisplayEXT(surfaceless) -> {hex(dpy) if dpy else 'NULL'}")
    egl.eglInitialize.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int),
    ]
    egl.eglInitialize.restype = ctypes.c_uint
    maj = ctypes.c_int()
    min_ = ctypes.c_int()
    if not egl.eglInitialize(ctypes.c_void_p(dpy), ctypes.byref(maj), ctypes.byref(min_)):
        print(f"eglInitialize failed, eglGetError=0x{egl.eglGetError():x}")
        return 4
    print(f"EGL {maj.value}.{min_.value}")

    # smithay/niri check the extension string before calling eglCreateImageKHR;
    # a driver can expose the entry point yet omit it from EGL_EXTENSIONS.
    egl.eglQueryString.argtypes = [ctypes.c_void_p, ctypes.c_int]
    egl.eglQueryString.restype = ctypes.c_char_p
    ext = egl.eglQueryString(ctypes.c_void_p(dpy), 0x3055)  # EGL_EXTENSIONS
    ext_text = ext.decode() if ext else ""
    for want in (
        "EGL_EXT_image_dma_buf_import",
        "EGL_EXT_image_dma_buf_import_modifiers",
        "EGL_MESA_image_dma_buf_export",
    ):
        print(f"  {want}: {'yes' if want in ext_text else 'NO'}")
    if "--extensions" in argv:
        print(ext_text)

    stride = width * 4
    size = stride * height
    fd = dma_heap_alloc(size)
    if fd < 0:
        return 1
    print(f"dma_heap {width}x{height} stride={stride} size={size} -> fd {fd}")

    attribs = [
        EGL_WIDTH, width,
        EGL_HEIGHT, height,
        EGL_LINUX_DRM_FOURCC_EXT, fourcc,
        EGL_DMA_BUF_PLANE0_FD_EXT, fd,
        EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
        EGL_DMA_BUF_PLANE0_PITCH_EXT, stride,
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, modifier & 0xFFFFFFFF,
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, (modifier >> 32) & 0xFFFFFFFF,
        EGL_NONE,
    ]
    arr = (ctypes.c_int * len(attribs))(*attribs)
    image_proto = ctypes.CFUNCTYPE(
        ctypes.c_void_p,
        ctypes.c_void_p,
        ctypes.c_void_p,
        ctypes.c_uint,
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_int),
    )
    image = image_proto(create_image)(
        ctypes.c_void_p(dpy), EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, None, arr
    )
    err = egl.eglGetError()
    print(f"eglCreateImageKHR -> {hex(image) if image else 'EGL_NO_IMAGE_KHR'}, eglGetError=0x{err:x}")
    os.close(fd)
    return 0 if image else 5


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
