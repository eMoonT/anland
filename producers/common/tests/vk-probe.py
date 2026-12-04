#!/usr/bin/env python3
"""vk-probe.py — minimal Vulkan loader probe for PanVK/kbase bring-up.

vulkaninfo aborts while testing the X11 WSI extensions on some PanVK builds,
which hides whether device enumeration itself works. This probe only creates
an instance and enumerates physical devices, so it reports:

  * the loader's ICD search result (VK_LOADER_DEBUG output goes to stderr)
  * whether any physical device is visible
  * the device name, if one is present

Usage:
  python3 vk-probe.py
  python3 vk-probe.py --ext              list device extensions
  python3 vk-probe.py --alloc=24         allocate 24 MiB on memory type 0
  python3 vk-probe.py --alloc=24 --type=1
  python3 vk-probe.py --alloc=24 --address   (with VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT)
  python3 vk-probe.py --import=24            (import a 24 MiB dma-buf, like Zink)
  python3 vk-probe.py --alloc=0 --bytes=25507840   (exact Zink allocation size)
  python3 vk-probe.py --dedicated-import=24        (import + dedicated, buffer)
  python3 vk-probe.py --image                      (external image + import + dedicated)
  python3 vk-probe.py --alloc=24 --repeat=32       (cumulative: 768 MiB in 24 MiB steps)
  python3 vk-probe.py --image --linear --alloc-size=25507840   (Zink's exact size)
  VK_LOADER_DEBUG=error,warn python3 vk-probe.py
"""

import ctypes
import ctypes.util
import os
import sys

VK_STRUCTURE_TYPE_APPLICATION_INFO = 0
VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO = 1
VK_API_VERSION_1_0 = (1 << 22) | (0 << 12) | 0


class VkApplicationInfo(ctypes.Structure):
    _fields_ = [
        ("sType", ctypes.c_int32),
        ("pNext", ctypes.c_void_p),
        ("pApplicationName", ctypes.c_char_p),
        ("applicationVersion", ctypes.c_uint32),
        ("pEngineName", ctypes.c_char_p),
        ("engineVersion", ctypes.c_uint32),
        ("apiVersion", ctypes.c_uint32),
    ]


class VkInstanceCreateInfo(ctypes.Structure):
    _fields_ = [
        ("sType", ctypes.c_int32),
        ("pNext", ctypes.c_void_p),
        ("flags", ctypes.c_uint32),
        ("pApplicationInfo", ctypes.POINTER(VkApplicationInfo)),
        ("enabledLayerCount", ctypes.c_uint32),
        ("ppEnabledLayerNames", ctypes.c_void_p),
        ("enabledExtensionCount", ctypes.c_uint32),
        ("ppEnabledExtensionNames", ctypes.c_void_p),
    ]


VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO = 2
VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO = 3
VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO = 5
VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO = 1000060000
VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT = 0x00000002
VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR = 1000074002
VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT = 0x00000200
DMA_HEAP_IOCTL_ALLOC = 0xC0184800
VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO = 12
VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO = 1000127000
VK_BUFFER_USAGE_TRANSFER_SRC_BIT = 0x00000001
VK_SHARING_MODE_EXCLUSIVE = 0
VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO = 14
VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO = 1000072000
VK_IMAGE_TYPE_2D = 1
VK_FORMAT_R8G8B8A8_UNORM = 37
VK_IMAGE_TILING_OPTIMAL = 0
VK_IMAGE_TILING_LINEAR = 1
VK_IMAGE_USAGE_TRANSFER_SRC_BIT = 0x00000001
VK_IMAGE_LAYOUT_UNDEFINED = 0
VK_SAMPLE_COUNT_1_BIT = 1


class VkDeviceQueueCreateInfo(ctypes.Structure):
    _fields_ = [
        ("sType", ctypes.c_int32),
        ("pNext", ctypes.c_void_p),
        ("flags", ctypes.c_uint32),
        ("queueFamilyIndex", ctypes.c_uint32),
        ("queueCount", ctypes.c_uint32),
        ("pQueuePriorities", ctypes.POINTER(ctypes.c_float)),
    ]


class VkDeviceCreateInfo(ctypes.Structure):
    _fields_ = [
        ("sType", ctypes.c_int32),
        ("pNext", ctypes.c_void_p),
        ("flags", ctypes.c_uint32),
        ("queueCreateInfoCount", ctypes.c_uint32),
        ("pQueueCreateInfos", ctypes.POINTER(VkDeviceQueueCreateInfo)),
        ("enabledLayerCount", ctypes.c_uint32),
        ("ppEnabledLayerNames", ctypes.c_void_p),
        ("enabledExtensionCount", ctypes.c_uint32),
        ("ppEnabledExtensionNames", ctypes.c_void_p),
        ("pEnabledFeatures", ctypes.c_void_p),
    ]


class VkExtent3D(ctypes.Structure):
    _fields_ = [
        ("width", ctypes.c_uint32),
        ("height", ctypes.c_uint32),
        ("depth", ctypes.c_uint32),
    ]


class VkImageCreateInfo(ctypes.Structure):
    _fields_ = [
        ("sType", ctypes.c_int32),
        ("pNext", ctypes.c_void_p),
        ("flags", ctypes.c_uint32),
        ("imageType", ctypes.c_int32),
        ("format", ctypes.c_int32),
        ("extent", VkExtent3D),
        ("mipLevels", ctypes.c_uint32),
        ("arrayLayers", ctypes.c_uint32),
        ("samples", ctypes.c_int32),
        ("tiling", ctypes.c_int32),
        ("usage", ctypes.c_uint32),
        ("sharingMode", ctypes.c_int32),
        ("queueFamilyIndexCount", ctypes.c_uint32),
        ("pQueueFamilyIndices", ctypes.c_void_p),
        ("initialLayout", ctypes.c_int32),
    ]


class VkExternalMemoryImageCreateInfo(ctypes.Structure):
    _fields_ = [
        ("sType", ctypes.c_int32),
        ("pNext", ctypes.c_void_p),
        ("handleTypes", ctypes.c_uint32),
    ]


class VkMemoryRequirements(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint64),
        ("alignment", ctypes.c_uint64),
        ("memoryTypeBits", ctypes.c_uint32),
    ]


class VkBufferCreateInfo(ctypes.Structure):
    _fields_ = [
        ("sType", ctypes.c_int32),
        ("pNext", ctypes.c_void_p),
        ("flags", ctypes.c_uint32),
        ("size", ctypes.c_uint64),
        ("usage", ctypes.c_uint32),
        ("sharingMode", ctypes.c_int32),
        ("queueFamilyIndexCount", ctypes.c_uint32),
        ("pQueueFamilyIndices", ctypes.c_void_p),
    ]


class VkMemoryDedicatedAllocateInfo(ctypes.Structure):
    _fields_ = [
        ("sType", ctypes.c_int32),
        ("pNext", ctypes.c_void_p),
        ("image", ctypes.c_void_p),
        ("buffer", ctypes.c_void_p),
    ]


class VkImportMemoryFdInfoKHR(ctypes.Structure):
    _fields_ = [
        ("sType", ctypes.c_int32),
        ("pNext", ctypes.c_void_p),
        ("handleType", ctypes.c_uint32),
        ("fd", ctypes.c_int32),
    ]


class VkMemoryAllocateFlagsInfo(ctypes.Structure):
    _fields_ = [
        ("sType", ctypes.c_int32),
        ("pNext", ctypes.c_void_p),
        ("flags", ctypes.c_uint32),
        ("deviceMask", ctypes.c_uint32),
    ]


class VkMemoryAllocateInfo(ctypes.Structure):
    _fields_ = [
        ("sType", ctypes.c_int32),
        ("pNext", ctypes.c_void_p),
        ("allocationSize", ctypes.c_uint64),
        ("memoryTypeIndex", ctypes.c_uint32),
    ]


class VkExtensionProperties(ctypes.Structure):
    _fields_ = [
        ("extensionName", ctypes.c_char * 256),
        ("specVersion", ctypes.c_uint32),
    ]


class VkMemoryType(ctypes.Structure):
    _fields_ = [
        ("propertyFlags", ctypes.c_uint32),
        ("heapIndex", ctypes.c_uint32),
    ]


class VkMemoryHeap(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint64),
        ("flags", ctypes.c_uint32),
    ]


class VkPhysicalDeviceMemoryProperties(ctypes.Structure):
    _fields_ = [
        ("memoryTypeCount", ctypes.c_uint32),
        ("memoryTypes", VkMemoryType * 32),
        ("memoryHeapCount", ctypes.c_uint32),
        ("memoryHeaps", VkMemoryHeap * 16),
    ]


class VkPhysicalDeviceProperties(ctypes.Structure):
    _fields_ = [
        ("apiVersion", ctypes.c_uint32),
        ("driverVersion", ctypes.c_uint32),
        ("vendorID", ctypes.c_uint32),
        ("deviceID", ctypes.c_uint32),
        ("deviceType", ctypes.c_int32),
        ("deviceName", ctypes.c_char * 256),
        ("pipelineCacheUUID", ctypes.c_uint8 * 16),
    ]


def print_extensions(vk, phys):
    vk.vkEnumerateDeviceExtensionProperties.argtypes = [
        ctypes.c_void_p,
        ctypes.c_char_p,
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.c_void_p,
    ]
    vk.vkEnumerateDeviceExtensionProperties.restype = ctypes.c_int
    count = ctypes.c_uint32(0)
    res = vk.vkEnumerateDeviceExtensionProperties(phys, None, ctypes.byref(count), None)
    if res != 0:
        print(f"vkEnumerateDeviceExtensionProperties -> {res}")
        return
    props = (VkExtensionProperties * count.value)()
    res = vk.vkEnumerateDeviceExtensionProperties(phys, None, ctypes.byref(count), props)
    if res != 0:
        print(f"vkEnumerateDeviceExtensionProperties(2) -> {res}")
        return
    names = sorted(p.extensionName.decode(errors="replace") for p in props)
    print(f"device extensions: {len(names)}")
    for n in names:
        print(f"  {n}")


def dma_heap_alloc(size):
    """Allocate a dma-buf from /dev/dma_heap/system, return the fd."""
    import fcntl
    import os
    import struct

    try:
        heap = os.open("/dev/dma_heap/system", os.O_RDWR)
    except OSError as exc:
        print(f"dma_heap unavailable: {exc}")
        return -1
    try:
        req = struct.pack("QIIQ", size, 0, 0, 0)
        out = fcntl.ioctl(heap, DMA_HEAP_IOCTL_ALLOC, req, True)
        _length, fd, _flags, _heap_flags = struct.unpack("QIIQ", out)
    finally:
        os.close(heap)
    return fd


def import_test(vk, phys, mib, type_index):
    """Import a dma-buf of the requested size, like Zink does for output buffers."""
    import os

    fd = dma_heap_alloc(mib * 1024 * 1024)
    if fd < 0:
        return 1
    print(f"dma_heap alloc {mib} MiB -> fd {fd}")

    prio = ctypes.c_float(1.0)
    queue = VkDeviceQueueCreateInfo(
        sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        queueFamilyIndex=0,
        queueCount=1,
        pQueuePriorities=ctypes.pointer(prio),
    )
    info = VkDeviceCreateInfo(
        sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        queueCreateInfoCount=1,
        pQueueCreateInfos=ctypes.pointer(queue),
    )
    vk.vkCreateDevice.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkDeviceCreateInfo),
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    vk.vkCreateDevice.restype = ctypes.c_int
    vk.vkAllocateMemory.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkMemoryAllocateInfo),
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    vk.vkAllocateMemory.restype = ctypes.c_int
    vk.vkFreeMemory.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    vk.vkDestroyDevice.argtypes = [ctypes.c_void_p, ctypes.c_void_p]

    device = ctypes.c_void_p()
    res = vk.vkCreateDevice(phys, ctypes.byref(info), None, ctypes.byref(device))
    print(f"vkCreateDevice -> {res}")
    if res != 0:
        os.close(fd)
        return res

    imp = VkImportMemoryFdInfoKHR(
        sType=VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
        handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
        fd=fd,
    )
    alloc = VkMemoryAllocateInfo(
        sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        pNext=ctypes.cast(ctypes.pointer(imp), ctypes.c_void_p),
        allocationSize=mib * 1024 * 1024,
        memoryTypeIndex=type_index,
    )
    mem = ctypes.c_void_p()
    res = vk.vkAllocateMemory(device, ctypes.byref(alloc), None, ctypes.byref(mem))
    print(f"vkAllocateMemory({mib} MiB, type {type_index}, IMPORT dma-buf) -> {res}")
    if res == 0:
        vk.vkFreeMemory(device, mem, None)
    vk.vkDestroyDevice(device, None)
    os.close(fd)
    return res


def image_dedicated_import_test(vk, phys, width, height, type_index, linear=False, alloc_size=None):
    """Create an external image, then import a dma-buf as its dedicated memory."""
    import os

    prio = ctypes.c_float(1.0)
    queue = VkDeviceQueueCreateInfo(
        sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        queueFamilyIndex=0,
        queueCount=1,
        pQueuePriorities=ctypes.pointer(prio),
    )
    info = VkDeviceCreateInfo(
        sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        queueCreateInfoCount=1,
        pQueueCreateInfos=ctypes.pointer(queue),
    )
    vk.vkCreateDevice.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkDeviceCreateInfo),
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    vk.vkCreateDevice.restype = ctypes.c_int
    vk.vkCreateImage.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkImageCreateInfo),
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    vk.vkCreateImage.restype = ctypes.c_int
    vk.vkGetImageMemoryRequirements.argtypes = [
        ctypes.c_void_p,
        ctypes.c_void_p,
        ctypes.POINTER(VkMemoryRequirements),
    ]
    vk.vkAllocateMemory.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkMemoryAllocateInfo),
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    vk.vkAllocateMemory.restype = ctypes.c_int
    vk.vkFreeMemory.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    vk.vkDestroyImage.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    vk.vkDestroyDevice.argtypes = [ctypes.c_void_p, ctypes.c_void_p]

    device = ctypes.c_void_p()
    res = vk.vkCreateDevice(phys, ctypes.byref(info), None, ctypes.byref(device))
    print(f"vkCreateDevice -> {res}")
    if res != 0:
        return res

    external = VkExternalMemoryImageCreateInfo(
        sType=VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
    )
    image_info = VkImageCreateInfo(
        sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        pNext=ctypes.cast(ctypes.pointer(external), ctypes.c_void_p),
        imageType=VK_IMAGE_TYPE_2D,
        format=VK_FORMAT_R8G8B8A8_UNORM,
        extent=VkExtent3D(width=width, height=height, depth=1),
        mipLevels=1,
        arrayLayers=1,
        samples=VK_SAMPLE_COUNT_1_BIT,
        tiling=VK_IMAGE_TILING_LINEAR if linear else VK_IMAGE_TILING_OPTIMAL,
        usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        sharingMode=VK_SHARING_MODE_EXCLUSIVE,
        initialLayout=VK_IMAGE_LAYOUT_UNDEFINED,
    )
    image = ctypes.c_void_p()
    res = vk.vkCreateImage(device, ctypes.byref(image_info), None, ctypes.byref(image))
    print(f"vkCreateImage({width}x{height}) -> {res}")
    if res != 0:
        vk.vkDestroyDevice(device, None)
        return res

    req = VkMemoryRequirements()
    vk.vkGetImageMemoryRequirements(device, image, ctypes.byref(req))
    print(f"image memory requirements: size={req.size} alignment={req.alignment} typeBits=0x{req.memoryTypeBits:x}")

    size = (req.size + 4095) & ~4095
    fd = dma_heap_alloc(size)
    if fd < 0:
        vk.vkDestroyImage(device, image, None)
        vk.vkDestroyDevice(device, None)
        return 1
    dedicated = VkMemoryDedicatedAllocateInfo(
        sType=VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        image=image,
    )
    imp = VkImportMemoryFdInfoKHR(
        sType=VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
        pNext=ctypes.cast(ctypes.pointer(dedicated), ctypes.c_void_p),
        handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
        fd=fd,
    )
    size_used = alloc_size if alloc_size is not None else req.size
    alloc = VkMemoryAllocateInfo(
        sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        pNext=ctypes.cast(ctypes.pointer(imp), ctypes.c_void_p),
        allocationSize=size_used,
        memoryTypeIndex=type_index,
    )
    mem = ctypes.c_void_p()
    res = vk.vkAllocateMemory(device, ctypes.byref(alloc), None, ctypes.byref(mem))
    note = "" if size_used == req.size else f" (requirements={req.size}, SHORT by {req.size - size_used})"
    print(f"vkAllocateMemory({size_used} bytes, type {type_index}, IMAGE + IMPORT + DEDICATED) -> {res}{note}")
    if res == 0:
        vk.vkFreeMemory(device, mem, None)
    vk.vkDestroyImage(device, image, None)
    vk.vkDestroyDevice(device, None)
    os.close(fd)
    return res


def dedicated_import_test(vk, phys, mib, type_index):
    """Import a dma-buf as a dedicated allocation, the way Zink does for images."""
    import os

    size = mib * 1024 * 1024
    fd = dma_heap_alloc(size)
    if fd < 0:
        return 1

    prio = ctypes.c_float(1.0)
    queue = VkDeviceQueueCreateInfo(
        sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        queueFamilyIndex=0,
        queueCount=1,
        pQueuePriorities=ctypes.pointer(prio),
    )
    info = VkDeviceCreateInfo(
        sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        queueCreateInfoCount=1,
        pQueueCreateInfos=ctypes.pointer(queue),
    )
    vk.vkCreateDevice.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkDeviceCreateInfo),
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    vk.vkCreateDevice.restype = ctypes.c_int
    vk.vkCreateBuffer.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkBufferCreateInfo),
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    vk.vkCreateBuffer.restype = ctypes.c_int
    vk.vkAllocateMemory.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkMemoryAllocateInfo),
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    vk.vkAllocateMemory.restype = ctypes.c_int
    vk.vkFreeMemory.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    vk.vkDestroyBuffer.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    vk.vkDestroyDevice.argtypes = [ctypes.c_void_p, ctypes.c_void_p]

    device = ctypes.c_void_p()
    res = vk.vkCreateDevice(phys, ctypes.byref(info), None, ctypes.byref(device))
    print(f"vkCreateDevice -> {res}")
    if res != 0:
        os.close(fd)
        return res

    buffer_info = VkBufferCreateInfo(
        sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        size=size,
        usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        sharingMode=VK_SHARING_MODE_EXCLUSIVE,
    )
    buf = ctypes.c_void_p()
    res = vk.vkCreateBuffer(device, ctypes.byref(buffer_info), None, ctypes.byref(buf))
    print(f"vkCreateBuffer({size} bytes) -> {res}")
    if res != 0:
        vk.vkDestroyDevice(device, None)
        os.close(fd)
        return res

    dedicated = VkMemoryDedicatedAllocateInfo(
        sType=VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        buffer=buf,
    )
    imp = VkImportMemoryFdInfoKHR(
        sType=VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
        pNext=ctypes.cast(ctypes.pointer(dedicated), ctypes.c_void_p),
        handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
        fd=fd,
    )
    alloc = VkMemoryAllocateInfo(
        sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        pNext=ctypes.cast(ctypes.pointer(imp), ctypes.c_void_p),
        allocationSize=size,
        memoryTypeIndex=type_index,
    )
    mem = ctypes.c_void_p()
    res = vk.vkAllocateMemory(device, ctypes.byref(alloc), None, ctypes.byref(mem))
    print(f"vkAllocateMemory({size} bytes, type {type_index}, IMPORT + DEDICATED) -> {res}")
    if res == 0:
        vk.vkFreeMemory(device, mem, None)
    vk.vkDestroyBuffer(device, buf, None)
    vk.vkDestroyDevice(device, None)
    os.close(fd)
    return res


def alloc_test(vk, phys, mib, type_index, device_address=False, size_bytes=None, repeat=1):
    prio = ctypes.c_float(1.0)
    queue = VkDeviceQueueCreateInfo(
        sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        queueFamilyIndex=0,
        queueCount=1,
        pQueuePriorities=ctypes.pointer(prio),
    )
    info = VkDeviceCreateInfo(
        sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        queueCreateInfoCount=1,
        pQueueCreateInfos=ctypes.pointer(queue),
    )
    vk.vkCreateDevice.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkDeviceCreateInfo),
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    vk.vkCreateDevice.restype = ctypes.c_int
    vk.vkAllocateMemory.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkMemoryAllocateInfo),
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    vk.vkAllocateMemory.restype = ctypes.c_int
    vk.vkFreeMemory.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    vk.vkDestroyDevice.argtypes = [ctypes.c_void_p, ctypes.c_void_p]

    device = ctypes.c_void_p()
    res = vk.vkCreateDevice(phys, ctypes.byref(info), None, ctypes.byref(device))
    print(f"vkCreateDevice -> {res}")
    if res != 0:
        return res

    flags_info = None
    if device_address:
        flags_info = VkMemoryAllocateFlagsInfo(
            sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
            flags=VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT,
            deviceMask=1,
        )
    size = size_bytes if size_bytes is not None else mib * 1024 * 1024
    alloc = VkMemoryAllocateInfo(
        sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        pNext=ctypes.cast(ctypes.pointer(flags_info), ctypes.c_void_p)
        if flags_info is not None
        else None,
        allocationSize=size,
        memoryTypeIndex=type_index,
    )
    suffix = " +DEVICE_ADDRESS" if device_address else ""
    held = []
    last = 0
    for i in range(repeat):
        mem = ctypes.c_void_p()
        last = vk.vkAllocateMemory(device, ctypes.byref(alloc), None, ctypes.byref(mem))
        if repeat > 1:
            print(f"  alloc #{i + 1}/{repeat} -> {last}")
        if last != 0:
            print(f"vkAllocateMemory({size} bytes, type {type_index}{suffix}) FAILED at #{i + 1} -> {last}")
            break
        held.append(mem)
    if repeat == 1:
        print(f"vkAllocateMemory({size} bytes, type {type_index}{suffix}) -> {last}")
    else:
        total = size * len(held) / (1024 * 1024)
        print(f"held {len(held)} allocations, {total:.1f} MiB total")
    for mem in held:
        vk.vkFreeMemory(device, mem, None)
    vk.vkDestroyDevice(device, None)
    return last


def main(alloc_mib=None, alloc_type=0, show_ext=False, device_address=False, import_mib=None, alloc_bytes=None, dedicated_mib=None, image_dedicated=False, repeat=1):
    name = ctypes.util.find_library("vulkan") or "libvulkan.so.1"
    try:
        vk = ctypes.CDLL(name)
    except OSError as exc:
        print(f"cannot load {name}: {exc}")
        return 2

    vk.vkCreateInstance.argtypes = [
        ctypes.POINTER(VkInstanceCreateInfo),
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    vk.vkCreateInstance.restype = ctypes.c_int
    vk.vkEnumeratePhysicalDevices.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.c_void_p,
    ]
    vk.vkEnumeratePhysicalDevices.restype = ctypes.c_int
    vk.vkDestroyInstance.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    vk.vkGetPhysicalDeviceMemoryProperties.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkPhysicalDeviceMemoryProperties),
    ]
    vk.vkGetPhysicalDeviceProperties.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(VkPhysicalDeviceProperties),
    ]

    app = VkApplicationInfo(
        sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,
        pApplicationName=b"vk-probe",
        applicationVersion=1,
        pEngineName=b"anland",
        engineVersion=1,
        apiVersion=VK_API_VERSION_1_0,
    )
    info = VkInstanceCreateInfo(
        sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        pApplicationInfo=ctypes.pointer(app),
    )
    instance = ctypes.c_void_p()
    res = vk.vkCreateInstance(ctypes.byref(info), None, ctypes.byref(instance))
    print(f"vkCreateInstance -> {res}")
    if res != 0:
        return 1

    count = ctypes.c_uint32(0)
    res = vk.vkEnumeratePhysicalDevices(instance, ctypes.byref(count), None)
    print(f"vkEnumeratePhysicalDevices -> {res}, count={count.value}")
    if res != 0:
        return 1

    if count.value:
        handles = (ctypes.c_void_p * count.value)()
        res = vk.vkEnumeratePhysicalDevices(instance, ctypes.byref(count), handles)
        print(f"second enumerate -> {res}")
        for i, handle in enumerate(handles):
            props = VkPhysicalDeviceProperties()
            vk.vkGetPhysicalDeviceProperties(handle, ctypes.byref(props))
            print(
                f"  [{i}] {props.deviceName.decode(errors='replace')} "
                f"vendor=0x{props.vendorID:04x} device=0x{props.deviceID:04x} "
                f"api={props.apiVersion >> 22}.{(props.apiVersion >> 12) & 0x3ff}"
            )
            mem = VkPhysicalDeviceMemoryProperties()
            vk.vkGetPhysicalDeviceMemoryProperties(handle, ctypes.byref(mem))
            for h in range(mem.memoryHeapCount):
                heap = mem.memoryHeaps[h]
                print(
                    f"      heap {h}: {heap.size / (1024 * 1024):.1f} MiB "
                    f"flags=0x{heap.flags:x}"
                )
            for t in range(mem.memoryTypeCount):
                mt = mem.memoryTypes[t]
                print(
                    f"      type {t}: heap={mt.heapIndex} "
                    f"flags=0x{mt.propertyFlags:x}"
                )
            if show_ext:
                print_extensions(vk, handle)
            if alloc_mib is not None:
                alloc_test(
                    vk, handle, alloc_mib or 0, alloc_type, device_address, alloc_bytes, repeat
                )
            if import_mib is not None:
                import_test(vk, handle, import_mib, alloc_type)
            if dedicated_mib is not None:
                dedicated_import_test(vk, handle, dedicated_mib, alloc_type)
            if image_dedicated:
                _alloc_size = None
                for _arg in sys.argv[1:]:
                    if _arg.startswith("--alloc-size="):
                        _alloc_size = int(_arg.split("=", 1)[1])
                image_dedicated_import_test(
                    vk,
                    handle,
                    3008,
                    2120,
                    alloc_type,
                    "--linear" in sys.argv[1:],
                    _alloc_size,
                )
    else:
        print("no physical devices: PanVK did not open a kbase node")
        print("check /dev/mali0 permissions and dmesg for kbase errors")

    # Destroying the instance and leaving through _exit avoids a loader
    # teardown crash that some ICDs trigger at process exit.
    vk.vkDestroyInstance(instance, None)
    sys.stdout.flush()
    os._exit(0)


def parse_alloc(argv):
    mib = None
    type_index = 0
    for arg in argv:
        if arg.startswith("--alloc="):
            mib = int(arg.split("=", 1)[1])
        elif arg.startswith("--type="):
            type_index = int(arg.split("=", 1)[1])
    return mib, type_index


if __name__ == "__main__":
    if "--help" in sys.argv:
        print(__doc__)
        sys.exit(0)
    _mib, _type = parse_alloc(sys.argv[1:])
    _import = None
    _bytes = None
    _dedicated = None
    _repeat = 1
    for _arg in sys.argv[1:]:
        if _arg.startswith("--import="):
            _import = int(_arg.split("=", 1)[1])
        elif _arg.startswith("--bytes="):
            _bytes = int(_arg.split("=", 1)[1])
        elif _arg.startswith("--dedicated-import="):
            _dedicated = int(_arg.split("=", 1)[1])
        elif _arg.startswith("--repeat="):
            _repeat = int(_arg.split("=", 1)[1])
    sys.exit(
        main(
            _mib,
            _type,
            "--ext" in sys.argv[1:],
            "--address" in sys.argv[1:],
            _import,
            _bytes,
            _dedicated,
            "--image" in sys.argv[1:],
            _repeat,
        )
    )
